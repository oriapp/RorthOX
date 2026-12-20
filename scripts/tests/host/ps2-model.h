/*
 * A fake 8042 controller with a keyboard behind it, for host checks and the ps2 fuzz target that
 * include the real kernel/keyboard/classic.c first. It answers the driver's port accesses,
 * records them and checks the rules every access must keep.
 *
 * Ports: a read of 0x64 is the status, bit 1 (input buffer full) set while ps2.ibf_reads counts
 * down or ps2.ibf_stuck is set; a read of 0x60 is the byte being delivered (ps2_deliver). A byte
 * written to 0x60 goes to the keyboard, which answers it into ps2.queue as its profile says:
 *   PS2_QEMU  QEMU 8.2 hw/input/ps2.c ps2_write_keyboard: any byte after 0xED is the LED value
 *             (also 0xED itself), 0xED starts the command, 0x00 is ACKed, every other byte gets
 *             RESEND. An answer goes in front of the key bytes already queued, and a write drops
 *             answers the driver hasn't read yet.
 *   PS2_IBM   IBM PS/2 keyboard (101/102 keys): a byte >= 0xED in place of the LED value cancels
 *             0xED with no LED change and runs as a new command; a byte that is no command gets
 *             RESEND. Answers queue behind the key bytes. Unlike a real one, it keeps sending keys
 *             while it waits for the LED byte (docs/devices.md, known limitations).
 * Faults: ps2.drop_answers loses the next n answers, ps2.resend_next answers the next n bytes with
 * RESEND and nothing else (a parity error), ps2.silent answers nothing.
 *
 * Rules checked on every access (counters in ps2, 0 when kept):
 *   ibf_violations   a write to 0x60 or 0x64 while the input buffer was full
 *   overlap          a byte to the keyboard while the one before is unanswered and not yet stale
 *                    (PS2_LED_TIMEOUT_TICKS): more than one LED update in flight
 *   answer_keys      a key pushed for an ACK or RESEND byte
 *   read_errors      not exactly one 0x60 read per IRQ, or a read of another port
 *   bad_keys         a key outside 1-255 and the KEY_* codes, or a console_show of a console
 *                    that doesn't exist
 *   bad_bytes        a write that is neither 0xAE to 0x64 nor 0xED or an LED byte (0-7) to 0x60
 * ps2.status_reads_max is the most status reads in one IRQ or in init.
 */
#ifndef HOST_PS2_MODEL_H
#define HOST_PS2_MODEL_H

#include <stdint.h>

enum ps2_profile
{
    PS2_QEMU,
    PS2_IBM,
};

#define PS2_MODEL_QUEUE 64
#define PS2_MODEL_WRITES 4096
#define PS2_MODEL_KEYS 4096

static struct
{
    enum ps2_profile profile;
    int wait_led; // the keyboard waits for the LED byte of 0xED
    int leds;     // the LED value it was last given (QEMU keeps the whole byte)
    int led_sets;
    // Bytes for the CPU, oldest first; answer[i] marks an ACK or RESEND from a command
    uint8_t queue[PS2_MODEL_QUEUE];
    uint8_t answer[PS2_MODEL_QUEUE];
    int count;
    int drop_answers, resend_next, silent, ibf_reads, ibf_stuck;
    // What the driver did: every write as (port << 8) | value
    int writes[PS2_MODEL_WRITES];
    int nwrites;
    int keyboard_writes;
    int keys[PS2_MODEL_KEYS];
    int nkeys;
    uint32_t ticks;
    uint32_t last_write_tick;
    int answered; // an ACK or RESEND reached the driver since its last byte to the keyboard
    int status_reads, status_reads_max, data_reads;
    int ibf_violations, overlap, answer_keys, read_errors, bad_keys, bad_bytes;
    uint8_t input; // the byte the IRQ reads
    INTERRUPT_CALLBACK_FUNCTION irq;
} ps2;

static void ps2_queue_byte(uint8_t byte, int answer, int front)
{
    if (ps2.count == PS2_MODEL_QUEUE)
    {
        return; // full: the byte is lost, like a keyboard buffer overrun
    }
    if (front)
    {
        for (int i = ps2.count; i > 0; i--)
        {
            ps2.queue[i] = ps2.queue[i - 1];
            ps2.answer[i] = ps2.answer[i - 1];
        }
        ps2.queue[0] = byte;
        ps2.answer[0] = answer;
    }
    else
    {
        ps2.queue[ps2.count] = byte;
        ps2.answer[ps2.count] = answer;
    }
    ps2.count++;
}

// A key byte from the keyboard, behind what is queued
static void ps2_key(uint8_t byte)
{
    ps2_queue_byte(byte, 0, 0);
}

static void ps2_answer(uint8_t byte)
{
    if (ps2.drop_answers > 0)
    {
        ps2.drop_answers--;
        return;
    }
    ps2_queue_byte(byte, 1, ps2.profile == PS2_QEMU);
}

static void ps2_keyboard_byte(uint8_t val)
{
    if (ps2.profile == PS2_QEMU)
    {
        // ps2_cqueue_reset: answers not read yet are gone
        int kept = 0;
        for (int i = 0; i < ps2.count; i++)
        {
            if (!ps2.answer[i])
            {
                ps2.queue[kept] = ps2.queue[i];
                ps2.answer[kept++] = 0;
            }
        }
        ps2.count = kept;
    }
    if (ps2.silent)
    {
        return;
    }
    if (ps2.resend_next > 0)
    {
        ps2.resend_next--;
        ps2_answer(0xfe);
        return;
    }
    if (ps2.wait_led && (ps2.profile == PS2_QEMU || val < 0xed))
    {
        ps2.wait_led = 0;
        ps2.leds = val;
        ps2.led_sets++;
        ps2_answer(0xfa);
        return;
    }
    ps2.wait_led = 0;
    if (val == 0xed)
    {
        ps2.wait_led = 1;
        ps2_answer(0xfa);
    }
    else if (val == 0x00 && ps2.profile == PS2_QEMU)
    {
        ps2_answer(0xfa);
    }
    else
    {
        ps2_answer(0xfe);
    }
}

static int ps2_input_full(void)
{
    return ps2.ibf_stuck || ps2.ibf_reads > 0;
}

unsigned char insb(unsigned short port)
{
    if (port == 0x64)
    {
        ps2.status_reads++;
        int full = ps2_input_full();
        if (ps2.ibf_reads > 0)
        {
            ps2.ibf_reads--;
        }
        return (full ? 0x02 : 0) | (ps2.count > 0 ? 0x01 : 0);
    }
    if (port != 0x60)
    {
        ps2.read_errors++;
        return 0;
    }
    ps2.data_reads++;
    return ps2.input;
}

void outb(unsigned short port, unsigned char val)
{
    if (ps2_input_full())
    {
        ps2.ibf_violations++;
    }
    if (ps2.nwrites < PS2_MODEL_WRITES)
    {
        ps2.writes[ps2.nwrites] = (port << 8) | val;
    }
    ps2.nwrites++;
    if (port == 0x60 ? val != 0xed && val > 7 : port != 0x64 || val != 0xae)
    {
        ps2.bad_bytes++;
    }
    if (port != 0x60)
    {
        return; // a controller command: only 0xAE, which needs no answer
    }
    if (ps2.keyboard_writes && !ps2.answered && ps2.ticks - ps2.last_write_tick < PS2_LED_TIMEOUT_TICKS)
    {
        ps2.overlap++;
    }
    ps2.keyboard_writes++;
    ps2.last_write_tick = ps2.ticks;
    ps2.answered = 0;
    ps2_keyboard_byte(val);
}

uint32_t pit_get_ticks(void)
{
    return ps2.ticks;
}

int idt_register_interrupt_callback(int vector, INTERRUPT_CALLBACK_FUNCTION callback)
{
    if (vector == ISR_KEYBOARD_INTERRUPT)
    {
        ps2.irq = callback;
    }
    return 0;
}

void keyboard_set_capslock(struct keyboard *keyboard, KEYBOARD_CAPS_LOCK_STATE state)
{
    keyboard->capslock_state = state;
}

KEYBOARD_CAPS_LOCK_STATE keyboard_get_capslock(struct keyboard *keyboard)
{
    return keyboard->capslock_state;
}

void keyboard_push(uint16_t key)
{
    if (key == 0 || (key > 0xff && (key < RORTHOX_KEY_UP || key > RORTHOX_KEY_PAGE_DOWN)))
    {
        ps2.bad_keys++;
    }
    if (ps2.nkeys < PS2_MODEL_KEYS)
    {
        ps2.keys[ps2.nkeys] = key;
    }
    ps2.nkeys++;
}

// Alt+F1 to Alt+F4 (kernel/task/process.c): a console that doesn't exist counts as a bad key
void console_show(int console)
{
    if (console < 0 || console >= RORTHOX_CONSOLES)
    {
        ps2.bad_keys++;
    }
}

// Ctrl+C (kernel/task/process.c): nobody has the keys here, so it ends nobody
struct process *process_current(void)
{
    return NULL;
}
int process_kill(struct process *process, int killer_pid)
{
    ps2.bad_keys++;
    return 0;
}

static void ps2_note_status_reads(int before)
{
    if (ps2.status_reads - before > ps2.status_reads_max)
    {
        ps2.status_reads_max = ps2.status_reads - before;
    }
}

// One IRQ1 with <byte> in the output buffer
static void ps2_deliver(uint8_t byte)
{
    int is_answer = byte == 0xfa || byte == 0xfe;
    int keys = ps2.nkeys, reads = ps2.data_reads, status = ps2.status_reads;
    if (is_answer)
    {
        ps2.answered = 1;
    }
    ps2.input = byte;
    ps2.irq(0);
    if (ps2.data_reads - reads != 1)
    {
        ps2.read_errors++;
    }
    if (is_answer && ps2.nkeys != keys)
    {
        ps2.answer_keys++;
    }
    ps2_note_status_reads(status);
}

// Deliver queued bytes, oldest first, at most <max>; how many went
static int ps2_pump(int max)
{
    int n = 0;
    while (ps2.count > 0 && n < max)
    {
        uint8_t byte = ps2.queue[0];
        ps2.count--;
        for (int i = 0; i < ps2.count; i++)
        {
            ps2.queue[i] = ps2.queue[i + 1];
            ps2.answer[i] = ps2.answer[i + 1];
        }
        ps2_deliver(byte);
        n++;
    }
    return n;
}

// A fresh keyboard and controller, then the driver's init (which sends the boot LED update)
static struct keyboard *ps2_boot(enum ps2_profile profile, int ibf_reads, int ibf_stuck)
{
    struct keyboard *keyboard = classic_init();
    __builtin_memset(&ps2, 0, sizeof(ps2));
    ps2.profile = profile;
    ps2.ibf_reads = ibf_reads;
    ps2.ibf_stuck = ibf_stuck;
    keyboard->init();
    ps2_note_status_reads(0);
    return keyboard;
}

// The rules of the header comment all kept. An IRQ writes at most one byte and init two, each
// after at most PS2_WRITE_POLLS status reads.
static int ps2_rules_kept(void)
{
    return !ps2.ibf_violations && !ps2.overlap && !ps2.answer_keys && !ps2.read_errors && !ps2.bad_keys &&
           !ps2.bad_bytes && ps2.status_reads_max <= 2 * PS2_WRITE_POLLS && ps2.irq;
}

#endif
