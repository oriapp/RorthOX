/*
 * Fuzz target for the PS/2 keyboard driver (scripts/fuzz.sh, docs/development.md): the real
 * kernel/keyboard/classic.c, scancode decoder and LED updates, behind the fake 8042 and keyboard of
 * scripts/tests/host/ps2-model.h. Every input boots the driver again. The input is a list of
 * two-byte events, an operation and its value:
 *   op & 7 = 0-3  the value arrives from the keyboard as one byte (one IRQ), ACK and RESEND included
 *            4    value bit 7: the bytes the keyboard queued are lost; else up to (value & 7) + 1
 *                 of them arrive
 *            5    value ticks pass
 *            6    the controller's input buffer shows full for the next value status reads
 *                 (255: until the next 6)
 *            7    faults: the next value & 3 answers get lost, the next (value >> 2) & 7 bytes get
 *                 RESEND, value bit 5 makes the keyboard silent or not
 *   op bit 7: boot again first, as an IBM keyboard when bit 6 is set, else as QEMU's. In the first
 *   event only, bit 5 also keeps the controller's input buffer full for good during the boot (init
 *   can write nothing; each refused write costs PS2_WRITE_POLLS status reads, so not more often).
 *
 * Checked on top of what the sanitizers report: the rules of ps2-model.h on every access (no write
 * with the input buffer full, at most one LED update in flight, no key for an ACK or RESEND, one
 * 0x60 read per IRQ, keys in range, bounded status reads, every byte to the keyboard 0xED or an LED
 * byte (0-7) and every controller command 0xAE). At the end, with the faults gone, the queued bytes
 * delivered and a press of Scroll Lock after the timeout, the update has ended, and after a second
 * press the keyboard shows the driver's lock states. When no ACK or RESEND came from the input
 * itself (only real answers), the first press must already get there.
 */
#include <stdint.h>
#include <stddef.h>
#include "keyboard/classic.c"
#include "host.h"
#include "ps2-model.h"

void abort(void) __attribute__((noreturn));

static void broken(const char *what)
{
    printf("fuzz ps2: %s (keyboard LEDs %d, waiting %d; driver phase %d wants %d)\n", what, ps2.leds, ps2.wait_led,
           (int)keyboard_leds.phase, keyboard_leds.wanted);
    fflush(0);
    abort();
}

static void check_rules(void)
{
    if (!ps2_rules_kept())
    {
        broken("a rule of the fake 8042 was broken");
    }
}

// The keyboard and the controller work again; the Scroll Lock press comes after the timeout
static void settle_and_press(void)
{
    ps2.drop_answers = ps2.resend_next = ps2.silent = ps2.ibf_reads = ps2.ibf_stuck = 0;
    ps2_pump(PS2_MODEL_QUEUE * 4);
    // Ends an E0 or E1 sequence and a held Scroll Lock, gives no key and toggles nothing
    ps2_deliver(0x9e);
    ps2_deliver(0x9e);
    ps2_deliver(0x9e);
    ps2_deliver(0xc6);
    ps2.ticks += PS2_LED_TIMEOUT_TICKS;
    ps2_key(0x46);
    ps2_key(0xc6);
    ps2_pump(PS2_MODEL_QUEUE * 4);
}

static int settled(void)
{
    return keyboard_leds.phase == PS2_LED_IDLE && !ps2.wait_led && ps2.leds == keyboard_leds.wanted;
}

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size);

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size)
{
    int foreign_answers = 0;
    ps2_boot(PS2_QEMU, 0, 0);
    for (unsigned long i = 0; i + 1 < size; i += 2)
    {
        uint8_t op = data[i], value = data[i + 1];
        if (op & 0x80)
        {
            ps2_boot(op & 0x40 ? PS2_IBM : PS2_QEMU, 0, i == 0 && (op & 0x20));
            foreign_answers = 0;
        }
        switch (op & 7)
        {
        case 4:
            if (value & 0x80)
            {
                ps2.count = 0;
            }
            else
            {
                ps2_pump((value & 7) + 1);
            }
            break;
        case 5:
            ps2.ticks += value;
            break;
        case 6:
            ps2.ibf_stuck = value == 255;
            ps2.ibf_reads = value == 255 ? 0 : value;
            break;
        case 7:
            ps2.drop_answers = value & 3;
            ps2.resend_next = (value >> 2) & 7;
            if (value & 0x20)
            {
                ps2.silent = !ps2.silent;
            }
            break;
        default:
            if (value == PS2_KEYBOARD_ACK || value == PS2_KEYBOARD_RESEND)
            {
                foreign_answers++;
            }
            ps2_deliver(value);
            break;
        }
        check_rules();
    }
    settle_and_press();
    check_rules();
    if (keyboard_leds.phase != PS2_LED_IDLE)
    {
        broken("an LED update still in flight after a working keyboard answered everything");
    }
    if (!foreign_answers && !settled())
    {
        broken("one LED update after the timeout did not bring the keyboard in step");
    }
    settle_and_press();
    check_rules();
    if (!settled())
    {
        broken("two LED updates did not bring the keyboard in step");
    }
    return 0;
}
