#include "disk.h"
#include "io/io.h"
#include "config.h"
#include "status.h"
#include "memory/memory.h"
#include "include/kernel/init.h"
#include "include/kernel/klog.h"
#include "include/kernel/sys.h"
#include "include/kernel/kconfig.h"
#include "include/kernel/assert.h"
#include "include/kernel/time/pit.h"
#include "interrupt/interrupt.h"
#include "arch/arch.h"
#include "task/task.h"
#include "boot/args.h"

// Primary ATA channel, legacy ports
#define ATA_DATA 0x1F0
#define ATA_ERROR 0x1F1 // read
#define ATA_SECTOR_COUNT 0x1F2
#define ATA_LBA_LOW 0x1F3
#define ATA_LBA_MID 0x1F4
#define ATA_LBA_HIGH 0x1F5
#define ATA_DRIVE_HEAD 0x1F6
#define ATA_STATUS 0x1F7         // read
#define ATA_COMMAND 0x1F7        // write
#define ATA_ALT_STATUS 0x3F6     // read, doesn't clear a pending drive interrupt
#define ATA_DEVICE_CONTROL 0x3F6 // write

// Device Control (ATA-6 7.8): bit 1 nIEN = 0 lets the selected drive drive INTRQ, bit 2 SRST = 0
// is no reset. Bit 3 is reserved in ATA-6 and drives don't check it; Linux (ATA_DEVCTL_OBS) and
// SeaBIOS write it as 1, and so do we.
#define ATA_DEVICE_CONTROL_IRQ 0x08
// The primary channel's INTRQ is IRQ 14, slave PIC input 6.
#define ATA_IRQ 14
#define ATA_IRQ_VECTOR (RORTHOX_PIC_SLAVE_VECTOR_BASE + ATA_IRQ - 8)

// Status register bits
#define ATA_SR_ERR 0x01
#define ATA_SR_DRQ 0x08
#define ATA_SR_DF 0x20
#define ATA_SR_DRDY 0x40
#define ATA_SR_BSY 0x80

// Error register: the drive aborted the command
#define ATA_ER_ABRT 0x04

#define ATA_CMD_READ_SECTORS 0x20
#define ATA_CMD_WRITE_SECTORS 0x30
#define ATA_CMD_FLUSH_CACHE 0xE7
#define ATA_CMD_IDENTIFY 0xEC
// Bits 7 and 5 are always 1, bit 6 selects LBA, bit 4 = 0 is the master drive
#define ATA_DRIVE_MASTER_LBA 0xE0
#define ATA_LBA28_LIMIT 0x10000000u
// A sector count register of 0 means 256 sectors
#define ATA_MAX_SECTORS 256
// Polling mode (while the kernel boots): status reads per wait before giving up. A count, not a
// time: interrupts are off and the PIT may not be set up yet.
#define ATA_POLL_LIMIT 1000000
// FLUSH CACHE may take much longer than a sector (ATA allows tens of seconds, and under QEMU it
// waits for the host to sync the image file). About 100 s at 1 us per status read, a few seconds
// under QEMU without KVM; it only runs out on a broken drive.
#define ATA_FLUSH_POLL_LIMIT 100000000
// IRQ mode (from the first program on): how long a wait may take, in PIT ticks. A drive in
// Standby may need up to 30 s to spin up when a command reaches the media (ATA-6 6.11.3), so the
// first wait after a command and the waits before one get 30 s (SeaBIOS waits 32 s, Linux 30 s).
// Between sectors and at the end of a command 10 s is plenty. FLUSH CACHE writes the drive's
// cache back and may need the spin-up too: 30 s, like libata's last try.
#define ATA_FIRST_TICKS (30 * PIT_FREQUENCY_HZ)
#define ATA_NEXT_TICKS (10 * PIT_FREQUENCY_HZ)
#define ATA_FLUSH_TICKS (30 * PIT_FREQUENCY_HZ)
// IRQ mode: status reads before each halt in a wait the drive raises no INTRQ for. About 1 ms on
// a real drive (an inb from it takes about 1 us), much less under QEMU.
#define ATA_SPIN_READS 1000
// Highest sector count a 28-bit command can reach (IDENTIFY words 60-61 never report more)
#define ATA_LBA28_SECTORS 0x0FFFFFFFu

struct disk disk;

// The driver's state, for rx-ata in gdb and the log lines. One command at a time: every caller
// holds the filesystem lock (fs/file.h), and no IRQ handler touches the drive's task file.
// 1 once disk_enable_interrupts has run: waits block until IRQ 14 or the next tick and end at a
// deadline in ticks. 0 while the kernel boots: waits count status reads.
static int ata_irq_mode;
// The command being run (0 when none) and the last status a wait read.
static unsigned char ata_command;
static unsigned char ata_last_status;
// Commands that ran out of time, and commands the drive ended with ERR or DF. Both wrap.
static unsigned int ata_timeouts;
static unsigned int ata_errors;
// The task that waits for the drive in IRQ mode. At most one: the filesystem lock is held around
// every command.
struct wait_queue ata_queue = WAIT_QUEUE_INIT;

#if IS_ENABLED(CONFIG_TEST_HOOKS)
// Test witnesses (debug and test builds only), read from outside by the disk tests: how many
// waiters ata_interrupt woke, and how many of those it resumed straight from ring 3; how many
// waits for an INTRQ blocked in ata_wait_irq, how many of those found their block already there,
// and how many gave the other tasks a turn after it. No timing shows the switch reliably, and a
// count of IRQ 14 alone doesn't either: how many of them find a waiter depends on how much host
// CPU QEMU gets. wakes and direct stay first: disk-concurrency reads them by offset.
static volatile struct
{
    unsigned int wakes;
    unsigned int direct;
    unsigned int waits;
    unsigned int ready;
    unsigned int yields;
} ata_test_counts;
_Static_assert(__builtin_offsetof(__typeof__(ata_test_counts), direct) == 4 &&
                   __builtin_offsetof(__typeof__(ata_test_counts), yields) == 16,
               "the disk tests read these counters by offset");
#endif

// One wait for the drive. The status register decides every wait: in IRQ mode an interrupt
// (expected, stale or spurious) only wakes the waiter, and it reads the status again.
struct ata_wait
{
    int limit;      // polling: status reads before giving up
    uint32_t ticks; // IRQ mode: ticks before giving up
    int spin;       // IRQ mode: 1 when the drive raises no INTRQ for this wait
    uint32_t start; // IRQ mode: the tick the wait started at
    uint32_t reads; // status reads so far
    uint32_t spun;  // IRQ mode: status reads since the last halt
};

// How the last failed wait ended, for the log line of its command.
static struct
{
    int timed_out;
    unsigned char status;
    unsigned int ticks;
    unsigned int reads;
} ata_failure;

// Status isn't valid for about 400 ns after a drive select, a command or a data block.
// Four alternate status reads is the usual way to wait that long. They don't touch a pending
// INTRQ (ATA-6 7.3.4).
static void ata_pause(void)
{
    for (int i = 0; i < 4; i++)
    {
        insb(ATA_ALT_STATUS);
    }
#if IS_ENABLED(CONFIG_TEST_HOOKS)
    // Test hook (boot word ata_slow=, boot/args.h): also spin ata_slow_kcycles thousand TSC
    // cycles. Three pauses per sector make the CPU, not the drive, the slow side of a transfer,
    // as on a host where every port access is slow (nested KVM). The boot's polled reads pay it
    // too. Nothing without a TSC.
    uint64_t start, now;
    if (ata_slow_kcycles && arch_cycles(&start))
    {
        uint64_t cycles = (uint64_t)ata_slow_kcycles * 1000;
        do
        {
            arch_cycles(&now);
        } while (now - start < cycles);
    }
#endif
}

// Wait kinds (ATA-6 6.3: when the drive raises INTRQ). A PIO data-in command (READ SECTORS,
// IDENTIFY DEVICE) raises it for each block's DRQ but not at its end; WRITE SECTORS not for the
// first block, then after each block; FLUSH CACHE at its end; any command that fails. Nothing
// raises it for the waits before a command. A wait with no INTRQ spins a while before each halt,
// so it doesn't cost a whole tick. A wait with an INTRQ blocks for it (ata_wait_irq) before it
// reads the status at all, as the ATA-6 host protocols do (9.5, 9.6: INTRQ_wait, then
// Check_Status): a status read clears the pending INTRQ (6.3, 7.15.4), and on a real 8259A a
// request whose line drops before the acknowledge comes as a spurious IRQ 15, so the waiter
// would sleep until the tick.
#define ATA_WAIT_INTRQ 0
#define ATA_WAIT_SPIN 1

static void ata_wait_start(struct ata_wait *w, int limit, uint32_t ticks, int spin)
{
    w->limit = limit;
    w->ticks = ticks;
    w->spin = spin;
    w->start = 0;
    w->reads = 0;
    w->spun = 0;
    if (ata_irq_mode)
    {
        // An IRQ handler that waited for the drive would block or halt with its own IRQ and
        // every lower-priority one still in service in the PIC.
        if (irq_callback_running())
        {
            PANIC("disk wait inside an IRQ handler", __FILE__, __LINE__);
        }
        w->start = pit_get_ticks();
    }
}

static unsigned char ata_wait_read(struct ata_wait *w)
{
    w->reads++;
    ata_last_status = insb(ATA_STATUS);
    return ata_last_status;
}

static void ata_wait_note(struct ata_wait *w, unsigned char status, int timed_out)
{
    ata_failure.timed_out = timed_out;
    ata_failure.status = status;
    ata_failure.ticks = ata_irq_mode ? pit_get_ticks() - w->start : 0;
    ata_failure.reads = w->reads;
}

// The drive ended the command with ERR or DF.
static int ata_wait_failed(struct ata_wait *w, unsigned char status)
{
    ata_wait_note(w, status, 0);
    return -EIO;
}

// The status read last isn't final. Returns 0 to read it again, -EIO when the wait has run out.
static int ata_wait_more(struct ata_wait *w, unsigned char status)
{
    if (!ata_irq_mode)
    {
        if (w->reads < (uint32_t)w->limit)
        {
            return 0;
        }
        ata_wait_note(w, status, 1);
        return -EIO;
    }

    // Ticks only come in while the task is blocked (or halted), so the status read after the
    // block that passed the deadline is the last one.
    if (pit_get_ticks() - w->start > w->ticks)
    {
        ata_wait_note(w, status, 1);
        return -EIO;
    }
    if (w->spin && ++w->spun < ATA_SPIN_READS)
    {
        return 0;
    }
    w->spun = 0;

    // Let other tasks run until IRQ 14 or the next tick, then read the status again. The status
    // read and this decision ran with IF=0: an INTRQ raised since that read waits in the PIC and
    // is taken as soon as another task (or the idle halt) turns interrupts on, and wakes this
    // task (on a real 8259A, a request the read took back first comes as a spurious IRQ 15, and
    // the tick wakes it). A lost or missing INTRQ costs at most a tick, never the result.
    // A wait with an INTRQ gets here only after ata_wait_irq's block ended early (a stale
    // request, or the tick) and the status still said BSY.
    KASSERT(irqs_disabled());
    struct task *task = task_current();
    if (task)
    {
        KASSERT(fs_lock_held_by(task) && !ata_queue.head);
        uint32_t deadline = pit_get_ticks() + 1;
        wait_queue_block(&ata_queue, &deadline);
    }
    else
    {
        // No task to block (none runs disk I/O like that today): halt until IRQ 14 or the next
        // tick instead. sti;hlt are back to back in IRQ_ON_AND_PAUSE, so the INTRQ above still
        // ends the halt. Still one command at a time: the lock is held with no task, and no
        // task waits for the drive.
        int depth;
        KASSERT(!fs_lock_owner(&depth) && depth > 0 && !ata_queue.head);
        IRQ_ON_AND_PAUSE();
    }
    return 0;
}

// IRQ mode with a task, a wait with an INTRQ: block until IRQ 14 (or the next tick) before the
// first status read of the wait. Nothing has read the status since the command or the last
// block (ata_pause reads only the alternate status) and IF has stayed 0, so an INTRQ already
// raised waits in the PIC and ends the block as soon as interrupts are on. The status then
// decides, as after every wake. So each data block is one wait, and IF opens once per block
// even when the drive is always ready first.
// The CPU time of a transfer is charged to it: IRQ 0 requested in the PIC now means a tick came
// while this task ran with IF=0 since its last block (IRQ 0 outranks the cascade that carries
// IRQ 14, so the tick is taken first wherever IF opens). Then it yields once after the wake,
// and every other runnable task gets a turn. Without that, a transfer whose blocks are always
// there (slow port accesses, real PIO) would keep the CPU until it ends.
static void ata_wait_irq(const struct ata_wait *w)
{
    if (!ata_irq_mode || w->spin)
    {
        return;
    }
    struct task *task = task_current();
    if (!task)
    {
        return;
    }
    KASSERT(irqs_disabled());
    KASSERT(fs_lock_held_by(task) && !ata_queue.head);
#if IS_ENABLED(CONFIG_TEST_HOOKS)
    // The alternate status doesn't clear a pending INTRQ (ATA-6 7.3.4).
    int ready = !(insb(ATA_ALT_STATUS) & ATA_SR_BSY);
#endif
    int charged = pic_irq_requested(PIT_IRQ);
    uint32_t deadline = pit_get_ticks() + 1;
    wait_queue_block(&ata_queue, &deadline);
#if IS_ENABLED(CONFIG_TEST_HOOKS)
    ata_test_counts.waits++;
    ata_test_counts.ready += ready;
    ata_test_counts.yields += charged;
#endif
    if (charged)
    {
        task_yield();
    }
}

// The task file may only be written while BSY and DRQ are both clear. ERR left over from the
// last command doesn't matter here, a new command clears it. No INTRQ.
static int ata_wait_idle(void)
{
    struct ata_wait w;
    ata_wait_start(&w, ATA_POLL_LIMIT, ATA_FIRST_TICKS, ATA_WAIT_SPIN);
    for (;;)
    {
        unsigned char status = ata_wait_read(&w);
        if (!(status & (ATA_SR_BSY | ATA_SR_DRQ)))
        {
            return 0;
        }
        if (ata_wait_more(&w, status) < 0)
        {
            return -EIO;
        }
    }
}

// Wait for the next sector. While BSY is set the other bits mean nothing.
static int ata_wait_data(uint32_t ticks, int spin)
{
    struct ata_wait w;
    ata_wait_start(&w, ATA_POLL_LIMIT, ticks, spin);
    ata_wait_irq(&w);
    for (;;)
    {
        unsigned char status = ata_wait_read(&w);
        if (!(status & ATA_SR_BSY))
        {
            if (status & (ATA_SR_ERR | ATA_SR_DF))
            {
                return ata_wait_failed(&w, status);
            }
            if (status & ATA_SR_DRQ)
            {
                return 0;
            }
        }
        if (ata_wait_more(&w, status) < 0)
        {
            return -EIO;
        }
    }
}

// After the last sector (or a command without data) the command must end without an error and
// without more data.
static int ata_wait_end(int limit, uint32_t ticks, int spin)
{
    struct ata_wait w;
    ata_wait_start(&w, limit, ticks, spin);
    ata_wait_irq(&w);
    for (;;)
    {
        unsigned char status = ata_wait_read(&w);
        if (!(status & ATA_SR_BSY))
        {
            if (status & (ATA_SR_ERR | ATA_SR_DF | ATA_SR_DRQ))
            {
                return ata_wait_failed(&w, status);
            }
            return 0;
        }
        if (ata_wait_more(&w, status) < 0)
        {
            return -EIO;
        }
    }
}

// The end of READ SECTORS and IDENTIFY DEVICE (no INTRQ), or of WRITE SECTORS (INTRQ).
static int ata_wait_done(int spin)
{
    return ata_wait_end(ATA_POLL_LIMIT, ATA_NEXT_TICKS, spin);
}

// WRITE SECTORS, FLUSH CACHE and IDENTIFY DEVICE also need DRDY before the command is written.
// No INTRQ.
static int ata_wait_ready(void)
{
    struct ata_wait w;
    ata_wait_start(&w, ATA_POLL_LIMIT, ATA_FIRST_TICKS, ATA_WAIT_SPIN);
    for (;;)
    {
        unsigned char status = ata_wait_read(&w);
        if (!(status & (ATA_SR_BSY | ATA_SR_DRQ)) && (status & ATA_SR_DRDY))
        {
            return 0;
        }
        if (ata_wait_more(&w, status) < 0)
        {
            return -EIO;
        }
    }
}

// Ends a command: a failed wait gets one log line and its counter. Other errors (a refused
// request, a drive that isn't an ATA disk) aren't drive failures.
static int ata_finish(int res, unsigned int lba, int count)
{
    if (res == -EIO)
    {
        // The error register only means something with ERR set.
        unsigned char error = (ata_failure.status & (ATA_SR_BSY | ATA_SR_ERR)) == ATA_SR_ERR ? insb(ATA_ERROR) : 0;
        if (ata_failure.timed_out)
        {
            ata_timeouts++;
            klog_warn("ata", "command 0x%x lba %u count %d timed out: status 0x%x error 0x%x after %u ticks, %u status reads (%u timeouts)",
                      ata_command, lba, count, ata_failure.status, error, ata_failure.ticks, ata_failure.reads, ata_timeouts);
        }
        else
        {
            ata_errors++;
            klog_err("ata", "command 0x%x lba %u count %d failed: status 0x%x error 0x%x after %u ticks, %u status reads (%u errors)",
                     ata_command, lba, count, ata_failure.status, error, ata_failure.ticks, ata_failure.reads, ata_errors);
        }
    }
    ata_command = 0;
    return res;
}

// Select the master drive for a write, flush or identify command and wait until it takes one.
static int ata_select(unsigned int lba)
{
    int res = ata_wait_idle();
    if (res < 0)
    {
        return res;
    }

    outb(ATA_DRIVE_HEAD, ATA_DRIVE_MASTER_LBA | ((lba >> 24) & 0x0F));
    ata_pause();
    return ata_wait_ready();
}

// Read 1 to 256 sectors from the primary master with LBA28 PIO (READ SECTORS). The caller has
// checked the request.
static int ata_read_sectors(unsigned int lba, int total, void *buf)
{
    int res = ata_wait_idle();
    if (res < 0)
    {
        return res;
    }

    outb(ATA_DRIVE_HEAD, ATA_DRIVE_MASTER_LBA | ((lba >> 24) & 0x0F));
    ata_pause();
    res = ata_wait_idle();
    if (res < 0)
    {
        return res;
    }

    outb(ATA_SECTOR_COUNT, (unsigned char)(total & 0xFF)); // 256 goes out as 0
    outb(ATA_LBA_LOW, (unsigned char)(lba & 0xFF));
    outb(ATA_LBA_MID, (unsigned char)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HIGH, (unsigned char)((lba >> 16) & 0xFF));
    outb(ATA_COMMAND, ATA_CMD_READ_SECTORS);
    ata_pause();

    // Between the command, or a block's transfer, and the next INTRQ wait nothing reads the
    // status register (ata_pause reads the alternate one): that read would take the INTRQ back.
    unsigned short *ptr = (unsigned short *)buf;
    for (int b = 0; b < total; b++)
    {
        // INTRQ with each block's DRQ. The first may need the drive to spin up.
        res = ata_wait_data(b == 0 ? ATA_FIRST_TICKS : ATA_NEXT_TICKS, ATA_WAIT_INTRQ);
        if (res < 0)
        {
            return res;
        }

        // Copy from hard disk to memory
        insw_string(ATA_DATA, ptr, RORTHOX_SECTOR_SIZE / 2);
        ptr += RORTHOX_SECTOR_SIZE / 2;
        ata_pause();
    }

    return ata_wait_done(ATA_WAIT_SPIN);
}

// Read 1 to 256 sectors from the primary master.
static int disk_read_sector(unsigned int lba, int total, void *buf)
{
    if (!buf || total < 1 || total > ATA_MAX_SECTORS)
    {
        return -EINVARG;
    }

    // The last sector must fit in 28 bits too
    if (lba >= ATA_LBA28_LIMIT || (unsigned int)(total - 1) > ATA_LBA28_LIMIT - 1 - lba)
    {
        return -EINVARG;
    }

    ata_command = ATA_CMD_READ_SECTORS;
    return ata_finish(ata_read_sectors(lba, total, buf), lba, total);
}

// IDENTIFY DEVICE on the primary master. Returns 0 and the number of sectors when the drive can be
// written by this driver: an ATA (not ATAPI) disk with LBA, FLUSH CACHE and 512-byte sectors.
// -ERDONLY when it can't, -EIO when the drive doesn't answer properly.
static int ata_identify(unsigned int *sectors_out)
{
    int res = ata_wait_idle();
    if (res < 0)
    {
        return res;
    }

    outb(ATA_DRIVE_HEAD, ATA_DRIVE_MASTER_LBA);
    ata_pause();

    // No ATA disk: QEMU reads 0 when the channel has no drive (an ATAPI drive also shows 0 after a reset),
    // and a bus without drives floats to 0xFF (that usually already timed out in the idle wait above: -EIO).
    unsigned char status = insb(ATA_STATUS);
    if (status == 0x00 || status == 0xFF)
    {
        return -ERDONLY;
    }

    res = ata_wait_ready();
    if (res < 0)
    {
        return res;
    }

    outb(ATA_COMMAND, ATA_CMD_IDENTIFY);
    ata_pause();

    // INTRQ with the DRQ of the one block
    res = ata_wait_data(ATA_FIRST_TICKS, ATA_WAIT_INTRQ);
    if (res < 0)
    {
        // An ATAPI drive (or anything else that isn't an ATA disk) aborts IDENTIFY DEVICE.
        status = insb(ATA_ALT_STATUS);
        if ((status & (ATA_SR_BSY | ATA_SR_DF | ATA_SR_ERR)) == ATA_SR_ERR && (insb(ATA_ERROR) & ATA_ER_ABRT))
        {
            return -ERDONLY;
        }
        return res;
    }

    // All 256 words must be read, or DRQ stays set and the drive ignores the next command.
    unsigned short general = 0, capabilities = 0, lba_low = 0, lba_high = 0;
    unsigned short command_set = 0, sector_size = 0, words_low = 0, words_high = 0;
    for (int i = 0; i < RORTHOX_SECTOR_SIZE / 2; i++)
    {
        unsigned short word = insw(ATA_DATA);
        switch (i)
        {
        case 0:
            general = word;
            break;
        case 49:
            capabilities = word;
            break;
        case 60:
            lba_low = word;
            break;
        case 61:
            lba_high = word;
            break;
        case 83:
            command_set = word;
            break;
        case 106:
            sector_size = word;
            break;
        case 117:
            words_low = word;
            break;
        case 118:
            words_high = word;
            break;
        default:
            break;
        }
    }
    ata_pause();
    res = ata_wait_done(ATA_WAIT_SPIN);
    if (res < 0)
    {
        return res;
    }

    // Word 0 bit 15: 0 for an ATA device. Word 0 bit 2: the rest of the data is incomplete.
    // Word 49 bit 9: LBA supported.
    if ((general & 0x8004) || !(capabilities & 0x0200))
    {
        return -ERDONLY;
    }

    // Words 60-61: sectors reachable with 28-bit commands.
    unsigned int sectors = lba_low | ((unsigned int)lba_high << 16);
    if (sectors == 0)
    {
        return -ERDONLY;
    }
    if (sectors > ATA_LBA28_SECTORS)
    {
        sectors = ATA_LBA28_SECTORS;
    }

    // Word 83 is valid when bits 15:14 are 01; bit 12: FLUSH CACHE supported.
    if ((command_set & 0xC000) != 0x4000 || !(command_set & 0x1000))
    {
        return -ERDONLY;
    }

    // Word 106 is valid when bits 15:14 are 01; bit 12 set: words 117-118 give the logical
    // sector size in words. Otherwise sectors are 512 bytes.
    if ((sector_size & 0xC000) == 0x4000 && (sector_size & 0x1000) &&
        (words_low | ((unsigned int)words_high << 16)) != RORTHOX_SECTOR_SIZE / 2)
    {
        return -ERDONLY;
    }

    *sectors_out = sectors;
    return 0;
}

// Write 1 to 256 sectors to the primary master with LBA28 PIO (WRITE SECTORS). The caller has
// checked the request.
static int ata_write_sectors(unsigned int lba, int total, const void *buf)
{
    int res = ata_select(lba);
    if (res < 0)
    {
        return res;
    }

    outb(ATA_SECTOR_COUNT, (unsigned char)(total & 0xFF)); // 256 goes out as 0
    outb(ATA_LBA_LOW, (unsigned char)(lba & 0xFF));
    outb(ATA_LBA_MID, (unsigned char)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HIGH, (unsigned char)((lba >> 16) & 0xFF));
    outb(ATA_COMMAND, ATA_CMD_WRITE_SECTORS);
    ata_pause();

    // Between a block's transfer and the next INTRQ wait (the next block or the end) nothing
    // reads the status register (ata_pause reads the alternate one): that read would take the
    // INTRQ back.
    const unsigned char *ptr = (const unsigned char *)buf;
    for (int b = 0; b < total; b++)
    {
        // The drive asks for each sector with DRQ. No INTRQ for the first, which may need the
        // drive to spin up; one after each sector sent.
        res = b == 0 ? ata_wait_data(ATA_FIRST_TICKS, ATA_WAIT_SPIN) : ata_wait_data(ATA_NEXT_TICKS, ATA_WAIT_INTRQ);
        if (res < 0)
        {
            return res;
        }

        // The first byte goes in the low half of each word, like insw reads it
        outsw_string(ATA_DATA, ptr, RORTHOX_SECTOR_SIZE / 2);
        ptr += RORTHOX_SECTOR_SIZE;
        ata_pause();
    }

    // The last data word doesn't mean the sector was written: wait until the drive is done.
    return ata_wait_done(ATA_WAIT_INTRQ);
}

// FLUSH CACHE has no data: BSY until the cache is on the media, then ERR/DF tell how it went.
// INTRQ at the end.
static int ata_flush(void)
{
    int res = ata_select(0);
    if (res < 0)
    {
        return res;
    }

    outb(ATA_COMMAND, ATA_CMD_FLUSH_CACHE);
    ata_pause();
    return ata_wait_end(ATA_FLUSH_POLL_LIMIT, ATA_FLUSH_TICKS, ATA_WAIT_INTRQ);
}

// IDENTIFY the drive once and keep the answer, failures too: a write that couldn't be checked
// stays refused until the next boot.
static int disk_check_writable(struct disk *idisk)
{
    if (!idisk->write_checked)
    {
        unsigned int sectors = 0;
        ata_command = ATA_CMD_IDENTIFY;
        idisk->write_status = ata_finish(ata_identify(&sectors), 0, 1);
        idisk->write_sectors = idisk->write_status == 0 ? sectors : 0;
        idisk->write_checked = 1;
    }
    return idisk->write_status;
}

int disk_write_capacity(struct disk *idisk, unsigned int *sectors)
{
    if (idisk != &disk)
    {
        return -EIO;
    }
    if (!sectors)
    {
        return -EINVARG;
    }

    int res = disk_check_writable(idisk);
    if (res < 0)
    {
        return res;
    }

    *sectors = idisk->write_sectors;
    return 0;
}

int disk_write_block(struct disk *idisk, unsigned int lba, int total, const void *buf)
{
    if (idisk != &disk)
    {
        return -EIO;
    }

    // Refuse a bad request before touching the drive
    if (!buf || total < 1 || total > ATA_MAX_SECTORS)
    {
        return -EINVARG;
    }
    if (lba >= ATA_LBA28_LIMIT || (unsigned int)(total - 1) > ATA_LBA28_LIMIT - 1 - lba)
    {
        return -EINVARG;
    }

    int res = disk_check_writable(idisk);
    if (res < 0)
    {
        return res;
    }

    // Every sector must lie inside the drive (the last one is write_sectors - 1)
    if (lba >= idisk->write_sectors || (unsigned int)total > idisk->write_sectors - lba)
    {
        return -EINVARG;
    }

    ata_command = ATA_CMD_WRITE_SECTORS;
    return ata_finish(ata_write_sectors(lba, total, buf), lba, total);
}

int disk_flush(struct disk *idisk)
{
    if (idisk != &disk)
    {
        return -EIO;
    }

    int res = disk_check_writable(idisk);
    if (res < 0)
    {
        return res;
    }

    ata_command = ATA_CMD_FLUSH_CACHE;
    return ata_finish(ata_flush(), 0, 0);
}

// Needs the heap and fs_init (the FAT16 resolve allocates and reads sectors)
int disk_search_and_init(void)
{
    memset(&disk, 0, sizeof(disk));
    disk.type = RORTHOX_DISK_TYPE_REAL;
    disk.sector_size = RORTHOX_SECTOR_SIZE;
    disk.id = 0;
    disk.filesystem = fs_resolve(&disk); // Set the filesystem
    if (disk.filesystem)
    {
        klog_info("fs", "disk 0: %s", disk.filesystem->name);
    }
    else
    {
        klog_warn("fs", "disk 0: no filesystem");
    }
    return 0;
}
device_initcall(disk_search_and_init);

// IRQ 14 is only a wakeup: the waiter reads the status itself. Reading it here as well clears
// the drive's pending interrupt (ATA-6 6.3), so its next INTRQ is a new edge for the PIC even
// when nobody waits. In QEMU the boot's polled reads leave one request in the slave PIC: it comes
// here right after the first program starts, and finds no wait.
// From ring 0 (the idle loop, or a halting wait with no task) it only wakes the waiter; the idle
// loop picks it. From ring 3 it switches to the waiter at once instead of at the next tick: the
// waiter holds the filesystem lock, so every other program's file call waits for it.
// interrupt_handler has saved the program's registers, and it runs again in ring 3 later.
static void ata_interrupt(struct interrupt_frame *frame)
{
    (void)insb(ATA_STATUS);
    struct task *woken = wake_up_one(&ata_queue);
#if IS_ENABLED(CONFIG_TEST_HOOKS)
    if (woken)
    {
        ata_test_counts.wakes++;
    }
#endif
    if (woken && arch_frame_from_user(frame))
    {
#if IS_ENABLED(CONFIG_TEST_HOOKS)
        ata_test_counts.direct++;
#endif
        // task_resume doesn't come back here: send the EOI (slave, then master) and count this
        // callback out first, as the timer does before task_next.
        pic_send_eoi(ATA_IRQ_VECTOR);
        irq_callback_abandon();
        task_resume(woken);
    }
}

void disk_enable_interrupts(void)
{
    KASSERT(irqs_disabled());
    // The Device/Head register may only be written while the drive is idle.
    if (ata_wait_idle() < 0)
    {
        klog_warn("ata", "drive busy (status 0x%x): disk waits keep polling", ata_last_status);
        return;
    }
    // Only the selected drive drives INTRQ (ATA-6 7.8.6), and nIEN may still be set from the BIOS.
    outb(ATA_DRIVE_HEAD, ATA_DRIVE_MASTER_LBA);
    ata_pause();
    outb(ATA_DEVICE_CONTROL, ATA_DEVICE_CONTROL_IRQ);
    // Clears what the boot reads left pending in the drive.
    (void)insb(ATA_STATUS);
    // The handler before the line is open.
    idt_register_interrupt_callback(ATA_IRQ_VECTOR, ata_interrupt);
    pic_unmask(ATA_IRQ);
    ata_irq_mode = 1;
    klog_debug("ata", "disk waits on IRQ %d", ATA_IRQ);
}

struct disk *disk_get(int index)
{
    if (index != 0)
    {
        return 0;
    }

    return &disk;
}

int disk_read_block(struct disk *idisk, unsigned int lba, int total, void *buf)
{
    if (idisk != &disk)
    {
        return -EIO;
    }

    return disk_read_sector(lba, total, buf);
}

/*
Init Example:
    1. call "disk_search_and_init()"
    2. call "disk_get(0);" // Sector 0
    3. call "disk_read_block(disk_get(0), 20, 4, &buf)" // Sector, lba 20, 4 sectors, buffer

Test:
    1. gdb
    2. add-symbol-file ../build/kernelfull.o 0x100000
    3. y
    4. break kernel.c:108
    5. target remote | qemu-system-i386 -hda /os.bin -S -gdb stdio
    6. type "c" to continue
    7. next
    8. print buf

Resources:
    https://wiki.osdev.org/ATA_PIO_Mode
    https://wiki.osdev.org/ATA_read/write_sectors
    https://wiki.osdev.org/PCI_IDE_Controller

Category:
        https://wiki.osdev.org/Category:ATA
*/