/*
 * Host check for scripts/tests/disk-read.sh: the ATA PIO read in kernel/disk/disk.c against a
 * model of the primary IDE channel. Builds the real disk.c with the host C compiler; insb, insw,
 * outb and outw are the model's ports. Each case runs in its own process.
 *
 * The model is one master drive with a status register that changes as it is read (every read of
 * 0x1F7 or 0x3F6 is one step). It records rule breaks:
 *   - a write to a task file register (0x1F1-0x1F7) while BSY or DRQ is set
 *   - a data read (0x1F0) without DRQ, or past the sectors asked for
 *   - a command with a wrong drive/LBA/count register
 *   - any other port
 * and it stops a case that keeps polling after HARD_CAP status reads (a read that never gives up).
 *
 * Cases: reads of 1, 3, 255 and 256 sectors (256 is count register 0), the last LBA28 sectors,
 * slow sectors (BSY for 50000 reads, with DRQ still set from the last sector), BSY or DRQ before
 * the command, ERR left over from the last command; ERR, ERR with DRQ, DF, DF with DRQ, BSY that
 * never ends, DRQ that never comes, on the first or a later sector or at the end of the command
 * (-EIO, nothing read from the failing sector, done within POLL_LIMIT status reads, and within
 * PROMPT_READS once the drive shows ERR, DF or a DRQ after the last sector); a good read after a
 * failed one; and requests that are refused before any port is touched (0, -1, 257 sectors, LBAs
 * past 28 bits, a NULL buffer, another disk).
 *
 * IRQ mode (the same driver after disk_enable_interrupts(), with ata-irq.h standing in for the timer
 * and the halt): the enable step registers the callback and then opens IRQ 14 (slave IR6) and nothing else, nIEN and SRST clear; good reads
 * of drives that stay busy halt the CPU instead of polling, whether INTRQ comes, comes stale before
 * the first halt, or never comes (the timer wakes it), also while the tick counter wraps; ERR, DF and
 * ERR after the last sector are taken at once; a drive that never answers (BSY, DRQ that never comes,
 * BSY before the command) gives -EIO after between 10 and 120 s of ticks, also across a wrap; a good
 * read follows a failed one; a read inside an IRQ callback panics. Polling mode may not call the timer,
 * the halt or the interrupt controller. Without disk_enable_interrupts the IRQ cases fail.
 *
 * Prints one line per failing case and "disk-ata host check: <failed> of <cases> cases failed".
 */
#include "host.h"
#include "config.h"
#include "status.h"
#include "fs/file.h"
#include "disk/disk.h"

void *memset(void *ptr, int c, unsigned long size);
int snprintf(char *s, unsigned long n, const char *fmt, ...);
void *malloc(unsigned long size);
unsigned int alarm(unsigned int seconds);

#define SECTOR_WORDS (RORTHOX_SECTOR_SIZE / 2)
// A wait that never ends is stopped here and reported.
#define HARD_CAP 20000000L
// A failing read must give up within this many status reads.
#define POLL_LIMIT 2000000L
// A slow drive that the driver must wait for.
#define SLOW_READS 50000
// ERR, DF or DRQ left after the last sector must be seen within this many status reads.
#define PROMPT_READS 100
// A dead drive must be given up on within this many status reads (poll mode). The IRQ mode cases set the
// limit to HARD_CAP: their bound is the deadline in ticks (ata-irq.h).
static long status_read_limit = POLL_LIMIT;

#define ST_ERR 0x01
#define ST_DRQ 0x08
#define ST_DF 0x20
#define ST_DRDY 0x40
#define ST_BSY 0x80

enum phase { PRE, IDLE, BUSY, DATA, DONE, FAILED };

static struct
{
    // How the drive behaves.
    long pre_reads;              // status reads before the drive is ready for a command (-1: never)
    unsigned char pre_status;    // status until then
    unsigned char idle_status;   // status when ready (0x50, or 0x41 after a failed command)
    long busy_reads;             // BSY reads before each sector's DRQ
    unsigned char busy_status;   // 0x80, or 0x88 (BSY with DRQ still set)
    int fail_sector;             // sector of the command that fails (-1: none)
    unsigned char fail_status;   // status from then on
    unsigned char end_status;    // status after the last sector (0x50 when all is well)

    // State.
    enum phase phase;
    long countdown;
    int sector, word, count;
    unsigned int lba;
    unsigned char regs[8];
    int commands;

    // What happened.
    long status_reads, data_words, port_ops, violations;
    long event_reads;            // status_reads when the failure or the end of the command came
    char first_violation[160];
} dev;

#include "ata-irq.h"

static int violation(const char *fmt, unsigned int a, unsigned int b)
{
    if (!dev.violations++)
    {
        snprintf(dev.first_violation, sizeof(dev.first_violation), fmt, a, b);
    }
    return 0;
}

static void drive_reset(void)
{
    memset(&dev, 0, sizeof(dev));
    dev.idle_status = 0x50;
    dev.busy_status = ST_BSY;
    dev.fail_sector = -1;
    dev.end_status = 0x50;
    dev.phase = IDLE;
}

static unsigned short pattern(unsigned int lba, int word)
{
    return (unsigned short)((lba ^ (lba >> 16)) * 31u + word * 7u + 0x1234u);
}

// Start sector dev.sector: busy for a while, then data (or the failure).
static void sector_start(void)
{
    dev.phase = BUSY;
    dev.countdown = dev.busy_reads;
}

static unsigned char status_now(void)
{
    switch (dev.phase)
    {
    case PRE: return dev.pre_status;
    case IDLE: return dev.idle_status;
    case BUSY: return dev.busy_status;
    case DATA: return 0x58;
    case DONE: return dev.end_status;
    case FAILED: return dev.fail_status;
    }
    return 0;
}

// The sector's BSY ends: its data (INTRQ with the DRQ) or its failure (INTRQ with the error).
static void busy_finish(void)
{
    if (dev.sector == dev.fail_sector)
    {
        dev.phase = FAILED;
        dev.event_reads = dev.status_reads;
    }
    else
    {
        dev.phase = DATA;
    }
    irq_intrq_raise();
}

// One status read: the drive moves on one step.
static unsigned char status_read(void)
{
    if (++dev.status_reads > HARD_CAP)
    {
        printf("    still polling after %ld status reads (status %02x)\n", HARD_CAP, status_now());
        fflush(0);
        _exit(3);
    }
    if (dev.phase == PRE && dev.pre_reads >= 0 && dev.countdown++ >= dev.pre_reads)
    {
        dev.phase = IDLE;
    }
    else if (dev.phase == BUSY)
    {
        if (dev.countdown > 0)
        {
            dev.countdown--;
        }
        else
        {
            busy_finish();
        }
    }
    return status_now();
}

// A halt (ata-irq.h): the drive moves on with the IRQ, or a tick of drive time passes.
static int drive_halt(int arrives)
{
    if (dev.phase == BUSY)
    {
        if (arrives)
        {
            dev.countdown = 0;
            busy_finish();
            return 1;
        }
        dev.countdown = dev.countdown > IRQ_TICK_READS ? dev.countdown - IRQ_TICK_READS : 0;
    }
    else if (dev.phase == PRE && dev.pre_reads > 0)
    {
        dev.countdown += IRQ_TICK_READS;
    }
    return 0;
}

unsigned char insb(unsigned short port)
{
    dev.port_ops++;
    if (port == 0x1F7)
    {
        unsigned char status = status_read();
        irq_status_read(status);
        return status;
    }
    if (port == 0x3F6)
    {
        return status_read();
    }
    if (port == 0x1F1)
    {
        return dev.phase == FAILED ? 0x04 : 0x00;
    }
    if (port >= 0x1F2 && port <= 0x1F6)
    {
        return dev.regs[port - 0x1F0];
    }
    violation("insb from port %x", port, 0);
    return 0xFF;
}

unsigned short insw(unsigned short port)
{
    dev.port_ops++;
    if (port != 0x1F0)
    {
        violation("insw from port %x", port, 0);
        return 0xFFFF;
    }
    if (dev.phase != DATA)
    {
        violation("data read without DRQ (status %02x, word %u)", status_now(), (unsigned int)dev.data_words);
        return 0xFFFF;
    }
    unsigned short value = pattern(dev.lba + dev.sector, dev.word);
    dev.data_words++;
    if (++dev.word == SECTOR_WORDS)
    {
        dev.word = 0;
        irq_block_done();
        if (++dev.sector == dev.count)
        {
            dev.phase = DONE;
            dev.event_reads = dev.status_reads;
        }
        else
        {
            sector_start();
        }
    }
    return value;
}

void outb(unsigned short port, unsigned char val)
{
    dev.port_ops++;
    if (irq_port_out(port, val))
    {
        return; // device control
    }
    if (port < 0x1F1 || port > 0x1F7)
    {
        violation("outb to port %x value %02x", port, val);
        return;
    }
    unsigned char status = status_now();
    if (status & (ST_BSY | ST_DRQ))
    {
        violation("outb to port %x while status is %02x", port, status);
        return; // the drive ignores it
    }
    dev.regs[port - 0x1F0] = val;
    if (port != 0x1F7)
    {
        return;
    }
    if (val != 0x20)
    {
        violation("command %02x instead of READ SECTORS (20)", val, 0);
        return;
    }
    // READ SECTORS: a new command clears the last command's error and the pending INTRQ.
    irq_intrq_clear();
    dev.commands++;
    if ((dev.regs[6] & 0xF0) != 0xE0)
    {
        violation("drive/head register %02x: not master with LBA", dev.regs[6], 0);
    }
    dev.lba = dev.regs[3] | (dev.regs[4] << 8) | (dev.regs[5] << 16) | ((dev.regs[6] & 0x0F) << 24);
    dev.count = dev.regs[2] ? dev.regs[2] : 256;
    dev.sector = 0;
    dev.word = 0;
    sector_start();
}

void outw(unsigned short port, unsigned short val)
{
    dev.port_ops++;
    violation("outw to port %x value %04x", port, val);
}

// disk.c's other dependencies.
const struct filesystem *fs_resolve(struct disk *disk)
{
    return 0;
}

// disk_search_and_init logs the disk's filesystem.
void klog(int level, const char *subsys, const char *fmt, ...)
{
}

static unsigned char *buffer;
#define BUFFER_SECTORS 260
#define CANARY 0xC5

static void buffer_fill(void)
{
    memset(buffer, CANARY, BUFFER_SECTORS * RORTHOX_SECTOR_SIZE);
}

static int bytes_untouched(int from)
{
    for (int i = from; i < BUFFER_SECTORS * RORTHOX_SECTOR_SIZE; i++)
    {
        if (buffer[i] != CANARY)
        {
            return 0;
        }
    }
    return 1;
}

static int report(const char *what, int ok)
{
    if (dev.violations)
    {
        printf("    %s: %s\n", what, dev.first_violation);
        return 1;
    }
    if (!ok)
    {
        return 1;
    }
    return 0;
}

// A read that must work: right result, every word, the right command, nothing past the buffer.
static int read_ok(const char *what, unsigned int lba, int count)
{
    buffer_fill();
    int res = disk_read_block(disk_get(0), lba, count, buffer);
    int ok = 1;
    if (res != 0)
    {
        printf("    %s: returned %d, expected 0\n", what, res);
        ok = 0;
    }
    else if (dev.commands != 1 || dev.lba != lba || dev.count != count)
    {
        printf("    %s: %d command(s), LBA %#x count %d, expected one for LBA %#x count %d\n",
               what, dev.commands, dev.lba, dev.count, lba, count);
        ok = 0;
    }
    else if (dev.data_words != (long)count * SECTOR_WORDS || dev.phase != DONE)
    {
        printf("    %s: read %ld words, expected %d\n", what, dev.data_words, count * SECTOR_WORDS);
        ok = 0;
    }
    else
    {
        unsigned short *words = (unsigned short *)buffer;
        for (int s = 0; s < count && ok; s++)
        {
            for (int w = 0; w < SECTOR_WORDS; w++)
            {
                if (words[s * SECTOR_WORDS + w] != pattern(lba + s, w))
                {
                    printf("    %s: sector %d word %d wrong in the buffer\n", what, s, w);
                    ok = 0;
                    break;
                }
            }
        }
        if (ok && !bytes_untouched(count * RORTHOX_SECTOR_SIZE))
        {
            printf("    %s: wrote past the sectors it read\n", what);
            ok = 0;
        }
    }
    return report(what, ok);
}

// A read that must fail with -EIO, give up in time and read nothing from the failing sector.
// prompt: the drive shows the failure (ERR, DF, DRQ after the end) without BSY, so the driver
// must stop within PROMPT_READS status reads instead of waiting for its limit.
static int read_fails(const char *what, unsigned int lba, int count, long words_expected, int prompt)
{
    buffer_fill();
    int res = disk_read_block(disk_get(0), lba, count, buffer);
    int ok = 1;
    if (res != -EIO)
    {
        printf("    %s: returned %d, expected %d\n", what, res, -EIO);
        ok = 0;
    }
    else if (dev.status_reads > status_read_limit)
    {
        printf("    %s: gave up only after %ld status reads (limit %ld)\n", what, dev.status_reads, status_read_limit);
        ok = 0;
    }
    else if (prompt && dev.status_reads - dev.event_reads > PROMPT_READS)
    {
        printf("    %s: %ld more status reads after the failure showed (limit %d)\n", what,
               dev.status_reads - dev.event_reads, PROMPT_READS);
        ok = 0;
    }
    else if (dev.data_words != words_expected)
    {
        printf("    %s: read %ld data words, expected %ld\n", what, dev.data_words, words_expected);
        ok = 0;
    }
    else if (!bytes_untouched(words_expected * 2))
    {
        printf("    %s: wrote to the buffer past the sectors that were read\n", what);
        ok = 0;
    }
    return report(what, ok);
}

// A request that must be refused before any port is touched.
static int refused(const char *what, unsigned int lba, int count, int null_buffer, int expected)
{
    buffer_fill();
    int res = disk_read_block(disk_get(0), lba, count, null_buffer ? 0 : buffer);
    int ok = 1;
    if (res >= 0 || (expected && res != expected))
    {
        printf("    %s: returned %d, expected %d\n", what, res, expected ? expected : -EINVARG);
        ok = 0;
    }
    else if (dev.port_ops != 0)
    {
        printf("    %s: touched the ports %ld time(s) before refusing\n", what, dev.port_ops);
        ok = 0;
    }
    else if (!bytes_untouched(0))
    {
        printf("    %s: wrote to the buffer\n", what);
        ok = 0;
    }
    return report(what, ok);
}

static int c_one(void) { return read_ok("1 sector at LBA 1000", 1000, 1); }
static int c_three(void) { return read_ok("3 sectors at LBA 0x5abcdef", 0x5ABCDEF, 3); }
static int c_255(void) { return read_ok("255 sectors", 0x123456, 255); }
static int c_256(void) { return read_ok("256 sectors ending at the last LBA28 sector", 0x0FFFFF00, 256); }
static int c_last(void) { return read_ok("the last LBA28 sector", 0x0FFFFFFF, 1); }

static int c_slow(void)
{
    dev.busy_reads = SLOW_READS;
    dev.busy_status = ST_BSY | ST_DRQ;
    return read_ok("3 slow sectors (BSY with DRQ for 50000 reads each)", 2000, 3);
}

static int c_pre_bsy(void)
{
    dev.phase = PRE;
    dev.pre_reads = SLOW_READS;
    dev.pre_status = ST_BSY | ST_DRQ;
    return read_ok("BSY and DRQ before the command", 3000, 2);
}

static int c_pre_drq(void)
{
    dev.phase = PRE;
    dev.pre_reads = 1000;
    dev.pre_status = ST_DRDY | ST_DRQ;
    return read_ok("DRQ left set before the command", 3000, 1);
}

static int c_stale_err(void)
{
    dev.idle_status = ST_DRDY | ST_ERR;
    return read_ok("ERR left from the last command", 4000, 2);
}

static int c_err(void)
{
    dev.fail_sector = 0;
    dev.fail_status = ST_DRDY | ST_ERR;
    return read_fails("ERR on the first sector", 5000, 1, 0, 1);
}

static int c_err_drq(void)
{
    dev.fail_sector = 0;
    dev.fail_status = ST_DRDY | ST_DRQ | ST_ERR;
    return read_fails("ERR with DRQ on the first sector", 5000, 1, 0, 1);
}

static int c_df(void)
{
    dev.fail_sector = 0;
    dev.fail_status = ST_DRDY | ST_DF;
    return read_fails("DF on the first sector", 5000, 2, 0, 1);
}

static int c_df_drq(void)
{
    dev.fail_sector = 0;
    dev.fail_status = ST_DRDY | ST_DF | ST_DRQ;
    return read_fails("DF with DRQ on the first sector", 5000, 1, 0, 1);
}

static int c_err_later(void)
{
    dev.fail_sector = 2;
    dev.fail_status = ST_DRDY | ST_ERR;
    return read_fails("ERR on sector 3 of 4", 6000, 4, 2 * SECTOR_WORDS, 1);
}

static int c_bsy_stuck(void)
{
    dev.fail_sector = 0;
    dev.fail_status = ST_BSY;
    return read_fails("BSY that never ends", 7000, 1, 0, 0);
}

static int c_bsy_drq_stuck(void)
{
    dev.fail_sector = 1;
    dev.fail_status = ST_BSY | ST_DRQ;
    return read_fails("BSY with DRQ that never ends, on sector 2", 7000, 2, SECTOR_WORDS, 0);
}

static int c_no_drq(void)
{
    dev.fail_sector = 0;
    dev.fail_status = 0x50;
    return read_fails("DRQ that never comes", 8000, 1, 0, 0);
}

static int c_end_err(void)
{
    dev.end_status = ST_DRDY | ST_ERR;
    return read_fails("ERR after the last sector", 9000, 2, 2 * SECTOR_WORDS, 1);
}

static int c_end_df(void)
{
    dev.end_status = ST_DRDY | ST_DF;
    return read_fails("DF after the last sector", 9000, 2, 2 * SECTOR_WORDS, 1);
}

static int c_end_drq(void)
{
    dev.end_status = 0x58;
    return read_fails("DRQ still set after the last sector", 9000, 1, SECTOR_WORDS, 1);
}

static int c_end_bsy(void)
{
    dev.end_status = ST_BSY;
    return read_fails("BSY that never ends after the last sector", 9000, 1, SECTOR_WORDS, 0);
}

static int c_pre_stuck(void)
{
    dev.phase = PRE;
    dev.pre_reads = -1;
    dev.pre_status = ST_BSY;
    int res = read_fails("BSY that never ends before the command", 9500, 1, 0, 0);
    if (!res && dev.commands != 0)
    {
        printf("    BSY that never ends before the command: a command was sent\n");
        res = 1;
    }
    return res;
}

static int c_after_failure(void)
{
    dev.fail_sector = 0;
    dev.fail_status = ST_DRDY | ST_ERR;
    if (read_fails("first of two reads, ERR", 10000, 1, 0, 1))
    {
        return 1;
    }
    // The drive stays in its error state (status 0x41) until the next command.
    dev.fail_sector = -1;
    dev.commands = 0;
    dev.data_words = 0;
    dev.status_reads = 0;
    return read_ok("a good read after a failed one", 11000, 2);
}

static int c_refused(void)
{
    int failed = 0;
    failed |= refused("0 sectors", 100, 0, 0, -EINVARG);
    failed |= refused("-1 sectors", 100, -1, 0, -EINVARG);
    failed |= refused("257 sectors", 100, 257, 0, -EINVARG);
    failed |= refused("100000 sectors", 100, 100000, 0, -EINVARG);
    failed |= refused("LBA 0x10000000 (29 bits)", 0x10000000, 1, 0, 0);
    failed |= refused("2 sectors from the last LBA28 sector", 0x0FFFFFFF, 2, 0, 0);
    failed |= refused("256 sectors from LBA 0xfffff01", 0x0FFFFF01, 256, 0, 0);
    failed |= refused("LBA 0xffffffff", 0xFFFFFFFF, 1, 0, 0);
    failed |= refused("a NULL buffer", 100, 1, 1, 0);
    struct disk other;
    buffer_fill();
    if (disk_read_block(&other, 100, 1, buffer) != -EIO || dev.port_ops != 0)
    {
        printf("    another disk: not refused with -EIO before the ports\n");
        failed = 1;
    }
    return failed;
}

// ---- IRQ mode: the driver as the kernel runs it after disk_enable_interrupts() ----

// disk_enable_interrupts() is the driver's switch to IRQ mode; without it every IRQ case fails.
extern void disk_enable_interrupts(void) __attribute__((weak));

// Switch to IRQ mode the way the kernel does, then forget the enable step's own port traffic.
// stale: halts that end at once with nothing changed (a request left over from before).
// A drive that is not ready for a command yet (set after the enable step, which selects the drive and
// must find it idle): BSY or the like for pre_arm.reads status reads, -1 for ever.
static struct
{
    int on;
    long reads;
    unsigned char status;
} pre_arm;

static int irq_begin(const char *what, int mode, int stale, uint32_t start_ticks)
{
    if (!disk_enable_interrupts)
    {
        printf("    %s: the driver has no IRQ mode (disk_enable_interrupts)\n", what);
        return 0;
    }
    irq.active = 1;
    irq.mode = mode;
    irq.stale = 0;
    irq.ticks = irq.start = start_ticks;
    disk_enable_interrupts();
    if (!enable_step_ok(what))
    {
        return 0;
    }
    dev.status_reads = 0;
    dev.port_ops = 0;
    irq.halts = 0;
    irq.stale = stale;
    irq_reset_pending();
    status_read_limit = HARD_CAP;
    if (pre_arm.on)
    {
        dev.phase = PRE;
        dev.pre_reads = pre_arm.reads;
        dev.pre_status = pre_arm.status;
        dev.countdown = 0;
    }
    return 1;
}

// A good read of a drive that is busy for 50000 status reads per sector: the CPU halts for it
// (at least once per sector, and far fewer status reads than polling would need).
static int irq_read(const char *what, int mode, int stale, uint32_t start_ticks, int count)
{
    dev.busy_reads = SLOW_READS;
    if (!irq_begin(what, mode, stale, start_ticks) || read_ok(what, 2000, count))
    {
        return 1;
    }
    if (irq.halts < count || dev.status_reads > 20000L * count)
    {
        printf("    %s: %ld halts and %ld status reads for %d busy sectors: it polled\n", what, irq.halts,
               dev.status_reads, count);
        return 1;
    }
    return 0;
}

// A read that must fail. dead: the drive never answers, so it is given up on by the deadline
// (in ticks); else the drive shows the failure and it is taken within a second of ticks.
static int irq_read_fails(const char *what, int mode, uint32_t start_ticks, unsigned int lba, int count,
                          long words_expected, int dead)
{
    if (!irq_begin(what, mode, 0, start_ticks) || read_fails(what, lba, count, words_expected, !dead))
    {
        return 1;
    }
    if (dead ? !gave_up_in_time(what) : irq.ticks - irq.start > IRQ_PROMPT_TICKS)
    {
        if (!dead)
        {
            printf("    %s: took %u ticks to see the failure\n", what, irq.ticks - irq.start);
        }
        return 1;
    }
    return 0;
}

static int c_irq_read(void)
{
    return irq_read("IRQ mode, INTRQ ends each wait", HALT_IRQ, 0, 100, 3);
}
static int c_irq_read_tick(void)
{
    return irq_read("IRQ mode, INTRQ never comes (timer wake only)", HALT_TICK, 0, 100, 3);
}
static int c_irq_read_stale(void)
{
    return irq_read("IRQ mode, a stale request ends the first halts", HALT_IRQ, 3, 100, 2);
}
static int c_irq_read_wrap(void)
{
    return irq_read("IRQ mode, the tick counter wraps inside the wait", HALT_TICK, 0, 0xFFFFFFF8u, 2);
}
static int c_irq_read_256(void)
{
    dev.busy_reads = 10;
    if (!irq_begin("IRQ mode, 256 sectors", HALT_IRQ, 0, 5))
    {
        return 1;
    }
    return read_ok("IRQ mode, 256 sectors", 0x123400, 256);
}

static int c_irq_err(void)
{
    dev.busy_reads = SLOW_READS;
    dev.fail_sector = 0;
    dev.fail_status = ST_DRDY | ST_ERR;
    return irq_read_fails("IRQ mode, ERR on the first sector", HALT_IRQ, 1, 5000, 1, 0, 0);
}

static int c_irq_df_later(void)
{
    dev.busy_reads = SLOW_READS;
    dev.fail_sector = 1;
    dev.fail_status = ST_DRDY | ST_DF;
    return irq_read_fails("IRQ mode, DF on sector 2 of 3", HALT_IRQ, 1, 6000, 3, SECTOR_WORDS, 0);
}

static int c_irq_end_err(void)
{
    dev.end_status = ST_DRDY | ST_ERR;
    return irq_read_fails("IRQ mode, ERR after the last sector", HALT_IRQ, 1, 9000, 2, 2 * SECTOR_WORDS, 0);
}

static int c_irq_stuck(void)
{
    dev.fail_sector = 0;
    dev.fail_status = ST_BSY;
    return irq_read_fails("IRQ mode, BSY that never ends", HALT_TICK, 1, 7000, 1, 0, 1);
}

static int c_irq_stuck_wrap(void)
{
    dev.fail_sector = 1;
    dev.fail_status = ST_BSY | ST_DRQ;
    return irq_read_fails("IRQ mode, BSY with DRQ that never ends, the tick counter wraps", HALT_TICK, 0xFFFFFF00u, 7000, 2,
                          SECTOR_WORDS, 1);
}

static int c_irq_no_drq(void)
{
    dev.fail_sector = 0;
    dev.fail_status = 0x50;
    return irq_read_fails("IRQ mode, DRQ that never comes", HALT_TICK, 1, 8000, 1, 0, 1);
}

static int c_irq_pre_stuck(void)
{
    pre_arm.on = 1;
    pre_arm.reads = -1;
    pre_arm.status = ST_BSY;
    int res = irq_read_fails("IRQ mode, BSY that never ends before the command", HALT_TICK, 1, 9500, 1, 0, 1);
    if (!res && dev.commands != 0)
    {
        printf("    IRQ mode, BSY that never ends before the command: a command was sent\n");
        res = 1;
    }
    return res;
}

static int c_irq_pre_slow(void)
{
    pre_arm.on = 1;
    pre_arm.reads = 5 * IRQ_TICK_READS;
    pre_arm.status = ST_BSY | ST_DRQ;
    if (!irq_begin("IRQ mode, BSY and DRQ for five ticks before the command", HALT_TICK, 0, 1))
    {
        return 1;
    }
    return read_ok("IRQ mode, BSY and DRQ for five ticks before the command", 3000, 2);
}

static int c_irq_after_failure(void)
{
    dev.fail_sector = 0;
    dev.fail_status = ST_DRDY | ST_ERR;
    dev.busy_reads = SLOW_READS;
    if (irq_read_fails("IRQ mode, first of two reads, ERR", HALT_IRQ, 1, 10000, 1, 0, 0))
    {
        return 1;
    }
    dev.fail_sector = -1;
    dev.commands = 0;
    dev.data_words = 0;
    dev.status_reads = 0;
    irq.halts = 0;
    return read_ok("IRQ mode, a good read after a failed one", 11000, 2);
}

// A disk wait must never run inside an IRQ callback: the driver stops the kernel (PANIC, which the
// model takes as a pass) before it halts with that IRQ in service.
static int c_irq_in_callback(void)
{
    if (!irq_begin("IRQ mode, a disk read inside an IRQ callback", HALT_IRQ, 0, 0))
    {
        return 1;
    }
    irq.in_callback = 1;
    irq.panic_expected = 1;
    buffer_fill();
    disk_read_block(disk_get(0), 100, 1, buffer);
    printf("    IRQ mode, a disk read inside an IRQ callback: it did not panic\n");
    return 1;
}

// ---- IRQ mode: INTRQ before Status, and the yield (ata-irq.h models INTRQ, the PIC and the ticks) ----

// 256 sectors that are ready when the driver looks: each block is still one wait for its INTRQ.
static int ready_blocks(int which)
{
    const char *what = "IRQ mode, ready blocks";
    irq_flavour(which);
    dev.busy_reads = 0;
    return !irq_begin(what, HALT_IRQ, 0, 100) || read_ok(what, 0x123400, 256) || !irq_waits_ok(what, 256);
}
FLAVOURS(ready_blocks)

// A tick pends after every 4th block of 256, with ready blocks or a drive that is busy at the Alternate
// Status read: the waiter yields for each tick it had pending, as many yields as ticks counted.
static int tick_yields(int which, long busy_reads, const char *what)
{
    irq_flavour(which);
    dev.busy_reads = busy_reads;
    irq.tick_every = 4;
    return !irq_begin(what, HALT_IRQ, 0, 100) || read_ok(what, 0x123400, 256) || !irq_yield_ok(what, 60);
}
static int yield_ready(int which)
{
    return tick_yields(which, 0, "IRQ mode, ticks across ready blocks");
}
static int yield_busy(int which)
{
    return tick_yields(which, SLOW_READS, "IRQ mode, ticks across blocks the drive is still busy with");
}
FLAVOURS(yield_ready)
FLAVOURS(yield_busy)

// The drive is busy and nothing pends: the ticks that wake the waiter are other tasks' time, no yield.
static int busy_no_yield(int which)
{
    const char *what = "IRQ mode, ticks while the drive is busy";
    irq_flavour(which);
    dev.busy_reads = SLOW_READS;
    return !irq_begin(what, HALT_TICK, 0, 100) || read_ok(what, 0x123400, 20) || !irq_no_yield_ok(what, 20);
}
FLAVOURS(busy_no_yield)

struct test_case
{
    const char *name;
    int (*run)(void);
};

static const struct test_case cases[] = {
    {"1 sector", c_one},
    {"3 sectors, LBA bits 24-27", c_three},
    {"255 sectors", c_255},
    {"256 sectors", c_256},
    {"last LBA28 sector", c_last},
    {"slow sectors", c_slow},
    {"BSY|DRQ before the command", c_pre_bsy},
    {"DRQ before the command", c_pre_drq},
    {"stale ERR", c_stale_err},
    {"ERR", c_err},
    {"ERR|DRQ", c_err_drq},
    {"DF", c_df},
    {"DF|DRQ", c_df_drq},
    {"ERR on a later sector", c_err_later},
    {"stuck BSY", c_bsy_stuck},
    {"stuck BSY|DRQ", c_bsy_drq_stuck},
    {"no DRQ", c_no_drq},
    {"ERR at the end", c_end_err},
    {"DF at the end", c_end_df},
    {"DRQ at the end", c_end_drq},
    {"BSY at the end", c_end_bsy},
    {"stuck BSY before the command", c_pre_stuck},
    {"good read after a failed one", c_after_failure},
    {"refused requests", c_refused},
    {"IRQ: reads, INTRQ", c_irq_read},
    {"IRQ: reads, timer only", c_irq_read_tick},
    {"IRQ: reads, stale request", c_irq_read_stale},
    {"IRQ: reads, tick counter wraps", c_irq_read_wrap},
    {"IRQ: 256 sectors", c_irq_read_256},
    {"IRQ: ERR", c_irq_err},
    {"IRQ: DF on a later sector", c_irq_df_later},
    {"IRQ: ERR at the end", c_irq_end_err},
    {"IRQ: stuck BSY", c_irq_stuck},
    {"IRQ: stuck BSY|DRQ, counter wraps", c_irq_stuck_wrap},
    {"IRQ: no DRQ", c_irq_no_drq},
    {"IRQ: stuck BSY before the command", c_irq_pre_stuck},
    {"IRQ: slow BSY before the command", c_irq_pre_slow},
    {"IRQ: good read after a failed one", c_irq_after_failure},
    {"IRQ: a read inside a callback panics", c_irq_in_callback},
    FLAVOUR_CASES("IRQ: ready blocks each wait", ready_blocks),
    FLAVOUR_CASES("IRQ: ticks across ready blocks yield", yield_ready),
    FLAVOUR_CASES("IRQ: ticks across busy blocks yield", yield_busy),
    FLAVOUR_CASES("IRQ: ticks while busy don't yield", busy_no_yield),
};

int main(void)
{
    int total = sizeof(cases) / sizeof(cases[0]);
    int failed = 0;
    buffer = malloc(BUFFER_SECTORS * RORTHOX_SECTOR_SIZE);
    if (!buffer)
    {
        return 2;
    }
    disk_search_and_init();
    for (int i = 0; i < total; i++)
    {
        fflush(0);
        pid_t pid = fork();
        if (pid == 0)
        {
            alarm(60);
            drive_reset();
            int res = cases[i].run();
            fflush(0);
            _exit(res ? 1 : 0);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("  FAIL %s%s\n", cases[i].name, WIFSIGNALED(status) ? " (killed)" : "");
            failed++;
        }
    }
    printf("disk-ata host check: %d of %d cases failed\n", failed, total);
    fflush(0);
    return failed ? 1 : 0;
}

// The string transfers go word by word through the model's own ports, low byte first,
// so the model still checks DRQ and the word count on every word.
void insw_string(unsigned short port, void *buf, unsigned int words)
{
    unsigned short *p = buf;
    for (unsigned int i = 0; i < words; i++)
    {
        p[i] = insw(port);
    }
}

void outsw_string(unsigned short port, const void *buf, unsigned int words)
{
    const unsigned char *p = buf;
    for (unsigned int i = 0; i < words; i++)
    {
        outw(port, (unsigned short)(p[2 * i] | (p[2 * i + 1] << 8)));
    }
}
