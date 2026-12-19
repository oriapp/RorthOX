/*
 * The keyboard LED updates of kernel/keyboard/classic.c against a fake 8042 and keyboard
 * (ps2-model.h): what the driver writes to ports 0x60 and 0x64, and which LEDs the keyboard ends
 * up with, with ACK, RESEND, lost answers, keys in between and a controller that won't take a byte.
 * Every case also checks the model's rules (no write with the input buffer full, one update in
 * flight, no key for an ACK or RESEND, one 0x60 read per IRQ, bounded status reads).
 * Each case runs in its own process with an alarm, so a driver that hangs fails the case.
 *
 *   host-keyboard-leds [case...]     all cases by default
 */
#include <stdint.h>
#include <stddef.h>
#include "keyboard/classic.c"
#include "host.h"
#include "ps2-model.h"

int strcmp(const char *a, const char *b);

static int checks, failed;

static void expect(int ok, const char *what)
{
    checks++;
    if (!ok)
    {
        failed++;
        printf("  not ok: %s\n", what);
    }
}

// The bytes written to the keyboard (0x60) from the <from>-th on, compared with <want>
static void expect_keyboard_bytes(int from, const int *want, int n, const char *what)
{
    int got[64], count = 0;
    for (int i = 0; i < ps2.nwrites && i < PS2_MODEL_WRITES; i++)
    {
        if (ps2.writes[i] >> 8 == 0x60)
        {
            if (count - from >= 0 && count - from < 64)
            {
                got[count - from] = ps2.writes[i] & 0xff;
            }
            count++;
        }
    }
    int ok = count - from == n;
    for (int i = 0; ok && i < n; i++)
    {
        ok = got[i] == want[i];
    }
    expect(ok, what);
    if (!ok)
    {
        printf("    got:");
        for (int i = 0; i < count - from && i < 64; i++)
        {
            printf(" %02x", got[i]);
        }
        printf("\n");
    }
}
#define BYTES(from, what, ...) \
    expect_keyboard_bytes(from, (const int[]){__VA_ARGS__}, sizeof((const int[]){__VA_ARGS__}) / sizeof(int), what)

static void expect_leds(int leds, const char *what)
{
    expect(ps2.leds == leds && !ps2.wait_led, what);
    if (ps2.leds != leds || ps2.wait_led)
    {
        printf("    keyboard LEDs %d (waiting for the LED byte: %d)\n", ps2.leds, ps2.wait_led);
    }
}

static void expect_rules(const char *what)
{
    expect(ps2_rules_kept(), what);
    if (!ps2_rules_kept())
    {
        printf("    ibf %d overlap %d answer keys %d reads %d bad keys %d bad bytes %d status reads %d\n",
               ps2.ibf_violations, ps2.overlap, ps2.answer_keys, ps2.read_errors, ps2.bad_keys, ps2.bad_bytes,
               ps2.status_reads_max);
    }
}

// A whole key press, and everything the keyboard and the driver say after it
static void press(uint8_t make)
{
    ps2_key(make);
    ps2_key(make | 0x80);
    ps2_pump(1000);
}

static void case_boot(void)
{
    for (int profile = PS2_QEMU; profile <= PS2_IBM; profile++)
    {
        ps2_boot(profile, 0, 0);
        expect(ps2.nwrites == 2 && ps2.writes[0] == 0x64ae && ps2.writes[1] == 0x60ed,
               "init enables the port, then sends 0xED");
        ps2_pump(1000);
        BYTES(0, "boot: 0xED, then Num Lock on (0x02) after the ACK", 0xed, 0x02);
        expect_leds(0x02, "boot: the keyboard shows Num Lock");
        expect(ps2.led_sets == 1 && ps2.nkeys == 0, "boot: one LED update, no key");
        expect_rules("boot: rules kept");
    }
    // The controller takes the bytes late: nothing is written before it does.
    ps2_boot(PS2_QEMU, 10, 0);
    ps2_pump(1000);
    expect(ps2.writes[0] == 0x64ae && ps2.status_reads >= 11, "boot: 0xAE waits for the input buffer");
    expect_leds(0x02, "boot with a slow controller: Num Lock shows");
    expect_rules("boot with a slow controller: rules kept");
}

static void case_locks(void)
{
    for (int profile = PS2_QEMU; profile <= PS2_IBM; profile++)
    {
        ps2_boot(profile, 0, 0);
        ps2_pump(1000);
        press(0x3a);
        expect_leds(0x06, "Caps Lock on: 0x06");
        press(0x45);
        expect_leds(0x04, "Num Lock off: 0x04");
        press(0x46);
        expect_leds(0x05, "Scroll Lock on: 0x05");
        BYTES(2, "one 0xED and one LED byte per lock key", 0xed, 0x06, 0xed, 0x04, 0xed, 0x05);
        // A held lock key repeats its make: one update per press
        ps2_key(0x3a);
        ps2_key(0x3a);
        ps2_key(0x3a);
        ps2_key(0xba);
        ps2_pump(1000);
        expect_leds(0x01, "held Caps Lock: one update, Caps off");
        BYTES(8, "held Caps Lock sends one update", 0xed, 0x01);
        press(0x1e);
        expect(ps2.nkeys == 1 && ps2.keys[0] == 'a', "a letter after the lock keys");
        expect_rules("lock keys: rules kept");
    }
}

static void case_resend(void)
{
    // 0xED gets RESEND twice, then the update goes through
    ps2_boot(PS2_QEMU, 0, 0);
    ps2_pump(1000);
    ps2.resend_next = 2;
    press(0x3a);
    BYTES(2, "RESEND of 0xED sends 0xED again", 0xed, 0xed, 0xed, 0x06);
    expect_leds(0x06, "after two RESENDs: Caps Lock shows");

    // The LED byte gets RESEND (a parity error; the keyboard still waits for it): start again at
    // 0xED, as IBM asks for (command and byte again)
    ps2_boot(PS2_IBM, 0, 0);
    ps2_pump(1000);
    ps2_key(0x45);
    ps2_pump(1); // 45: 0xED out, its ACK queued
    ps2.resend_next = 1;
    ps2_pump(1000);
    BYTES(2, "RESEND of the LED byte starts again at 0xED", 0xed, 0x00, 0xed, 0x00);
    expect_leds(0x00, "after a RESEND of the LED byte: Num Lock off shows");

    // A keyboard that always answers RESEND: 0xED and 3 resends, then nothing more
    ps2_boot(PS2_QEMU, 0, 0);
    ps2_pump(1000);
    ps2.resend_next = 1000;
    press(0x46);
    BYTES(2, "RESEND forever: 0xED and three more, then it gives up", 0xed, 0xed, 0xed, 0xed);
    ps2_pump(1000);
    expect(ps2.count == 0, "nothing left to answer");
    // The next lock key starts a new update
    ps2.resend_next = 0;
    press(0x46);
    BYTES(6, "the next lock key starts a new update", 0xed, 0x02);
    expect_leds(0x02, "after giving up, the next update works");
    expect_rules("resend: rules kept");

    // The LED byte gets RESEND, then 0xED three times: the driver gives up while the keyboard
    // still waits for the LED byte, so the next update must run once more to bring it in step
    for (int profile = PS2_QEMU; profile <= PS2_IBM; profile++)
    {
        ps2_boot(profile, 0, 0);
        ps2.resend_next = 4;
        ps2_pump(1000);
        BYTES(0, "RESEND of the LED byte and 0xED: it gives up", 0xed, 0x02, 0xed, 0xed, 0xed);
        expect(ps2.wait_led, "the keyboard still waits for the LED byte");
        press(0x45);
        expect_leds(0x00, "giving up after the ACK of 0xED: the next update shows Num Lock off");
        expect_rules("resend after the ACK of 0xED: rules kept");
    }
}

static void case_toggle(void)
{
    // A lock key between 0xED and its ACK: the LED byte sent is the newest state
    ps2_boot(PS2_IBM, 0, 0);
    ps2_pump(1000);
    ps2_key(0x3a);
    ps2_key(0x45);
    ps2_pump(1000);
    BYTES(2, "toggle before the ACK of 0xED: one update with the newest state", 0xed, 0x04);
    expect_leds(0x04, "toggle before the ACK of 0xED: Caps on, Num off");

    // A lock key between the LED byte and its ACK: the update ends, then the newest state once more
    ps2_boot(PS2_IBM, 0, 0);
    ps2_pump(1000);
    ps2_key(0x3a);
    ps2_pump(1); // 3A: 0xED out, its ACK queued
    ps2_key(0x45);
    ps2_pump(1); // ACK: 0x06 out, its ACK queued behind 45
    ps2_pump(1000);
    BYTES(2, "toggle before the ACK of the LED byte: the newest state is sent once more", 0xed, 0x06, 0xed, 0x04);
    expect_leds(0x04, "toggle before the ACK of the LED byte: Caps on, Num off");
    expect_rules("toggle during an update: rules kept");
}

static void case_keys_between(void)
{
    // A key the keyboard had already queued before the ACK of 0xED: ED, 1E, FA, 02, FA gives 'a'
    ps2_boot(PS2_IBM, 0, 0);
    ps2_queue_byte(0x1e, 0, 1);
    ps2_queue_byte(0x9e, 0, 0);
    ps2_pump(1000);
    expect(ps2.nkeys == 1 && ps2.keys[0] == 'a', "key between 0xED and its ACK: 'a'");
    expect_leds(0x02, "key between 0xED and its ACK: Num Lock shows");
    // And between the LED byte and its ACK
    ps2_key(0x3a);
    ps2_pump(2); // 3A, ACK of 0xED: the LED byte is out
    ps2_queue_byte(0x30, 0, 1);
    ps2_pump(1000);
    expect(ps2.nkeys == 2 && ps2.keys[1] == 'B', "key between the LED byte and its ACK: 'B' (Caps on)");
    expect_leds(0x06, "key between the LED byte and its ACK: Caps Lock shows");
    expect_rules("keys in between: rules kept");
}

static void case_late_answers(void)
{
    // No update in flight: ACK and RESEND give no key, write nothing and leave E0 and E1 alone
    ps2_boot(PS2_QEMU, 0, 0);
    ps2_pump(1000);
    int writes = ps2.nwrites;
    static const struct
    {
        const char *name;
        uint8_t bytes[8];
        int n, key;
    } sequences[] = {
        {"ACK alone", {0xfa}, 1, 0},
        {"RESEND alone", {0xfe}, 1, 0},
        {"E0 ACK 48 is still Up", {0xe0, 0xfa, 0x48}, 3, RORTHOX_KEY_UP},
        {"E0 RESEND 48 is still Up", {0xe0, 0xfe, 0x48}, 3, RORTHOX_KEY_UP},
        {"E1 1D ACK 45 (Pause) leaves Num Lock on", {0xe1, 0x1d, 0xfa, 0x45, 0x4f}, 5, '1'},
        {"E1 RESEND 1D 45 (Pause) leaves Num Lock on", {0xe1, 0xfe, 0x1d, 0x45, 0x4f}, 5, '1'},
    };
    for (unsigned s = 0; s < sizeof(sequences) / sizeof(sequences[0]); s++)
    {
        int keys = ps2.nkeys;
        for (int i = 0; i < sequences[s].n; i++)
        {
            ps2_deliver(sequences[s].bytes[i]);
        }
        int want = sequences[s].key != 0;
        expect(ps2.nkeys - keys == want && (!want || ps2.keys[keys] == sequences[s].key), sequences[s].name);
    }
    expect(ps2.nwrites == writes, "late answers write nothing");
    expect_rules("late answers: rules kept");
}

static void case_input_full(void)
{
    // The controller never takes a byte: init comes back, nothing is written
    ps2_boot(PS2_QEMU, 0, 1);
    expect(ps2.nwrites == 0, "input buffer full for good: init writes nothing");
    press(0x3a);
    expect(ps2.nwrites == 0, "input buffer full for good: a lock key writes nothing");
    expect_rules("input buffer full for good: rules kept");
    // Once it takes bytes again, the next lock key sets the LEDs
    ps2.ibf_stuck = 0;
    press(0x3a);
    expect_leds(0x02, "input buffer free again: Caps off, Num on");
    // Stuck in the middle of an update (the LED byte can't go out), then free again
    ps2_key(0x3a);
    ps2_pump(1); // 0xED out
    ps2.ibf_stuck = 1;
    ps2_pump(1000); // the ACK: the LED byte can't be written
    expect(ps2.wait_led, "stuck before the LED byte: the keyboard waits for it");
    ps2.ibf_stuck = 0;
    press(0x46);
    expect_leds(0x07, "input buffer free again: Caps, Num and Scroll show");
    // The same with LEDs 0 as the next state: QEMU takes the next 0xED as the LED byte and ACKs
    // the 0x00 that follows as a command, so only the extra full update gets the LEDs right
    ps2_key(0xba); // (Caps Lock was left held above)
    press(0x3a);   // 0x03
    press(0x45);   // 0x01
    press(0x46);   // 0x00
    ps2_key(0x46); // 0x01, but only 0xED goes out
    ps2_pump(1);
    ps2.ibf_stuck = 1;
    ps2_pump(1000);
    ps2.ibf_stuck = 0;
    ps2_key(0xc6);
    press(0x46);
    expect_leds(0x00, "stuck before the LED byte, then LEDs 0: all off");
    expect_rules("input buffer full mid-update: rules kept");
}

static void case_stale(void)
{
    // A lost ACK: the update stays in flight until PS2_LED_TIMEOUT_TICKS passed, then a lock key restarts it
    for (int profile = PS2_QEMU; profile <= PS2_IBM; profile++)
    {
        ps2_boot(profile, 0, 0);
        ps2_pump(1000); // (the boot update)
        ps2.drop_answers = 1;
        press(0x3a);
        BYTES(2, "lost ACK of 0xED: nothing more", 0xed);
        ps2.ticks += PS2_LED_TIMEOUT_TICKS - 1;
        press(0x46);
        BYTES(2, "a lock key before the timeout waits", 0xed);
        ps2.ticks += 1;
        press(0x45);
        expect_leds(0x05, "a lock key after the timeout restarts: Caps and Scroll");
        expect_rules("stale update: rules kept");
    }
}

static void case_restart_waiting(void)
{
    // The keyboard got 0xED, its ACK got lost, and it still waits for the LED byte when the
    // driver restarts. QEMU takes the new 0xED as the LED byte (237) and the LED byte as a command.
    static const struct
    {
        const char *name;
        uint8_t make;
        int leds;
    } cases[] = {
        {"restart to LEDs 0 (QEMU ACKs a 0x00 command)", 0x45, 0x00},
        {"restart to LEDs 6 (QEMU RESENDs the LED byte)", 0x3a, 0x06},
    };
    for (int profile = PS2_QEMU; profile <= PS2_IBM; profile++)
    {
        for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
        {
            ps2_boot(profile, 0, 0);
            ps2.count = 0; // the ACK of the boot 0xED got lost
            expect(ps2.wait_led, "the keyboard waits for the LED byte");
            ps2.ticks += PS2_LED_TIMEOUT_TICKS;
            press(cases[c].make);
            expect_leds(cases[c].leds, cases[c].name);
            expect_rules("restart while the keyboard waits: rules kept");
        }
    }
    // A keyboard that never answers: every lock key after the timeout sends one 0xED, nothing hangs
    ps2_boot(PS2_QEMU, 0, 0);
    ps2.count = 0;
    ps2.silent = 1;
    for (int i = 0; i < 10; i++)
    {
        ps2.ticks += PS2_LED_TIMEOUT_TICKS;
        press(0x46);
    }
    expect(ps2.keyboard_writes == 11, "silent keyboard: one 0xED at boot and one per lock key");
    expect_rules("silent keyboard: rules kept");
}

int main(int argc, char **argv)
{
    static const struct
    {
        const char *name;
        void (*run)(void);
    } cases[] = {
        {"boot", case_boot},
        {"locks", case_locks},
        {"resend", case_resend},
        {"toggle", case_toggle},
        {"keys-between", case_keys_between},
        {"late-answers", case_late_answers},
        {"input-full", case_input_full},
        {"stale", case_stale},
        {"restart-waiting", case_restart_waiting},
    };
    int total_failed = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int wanted = argc < 2;
        for (int a = 1; a < argc; a++)
        {
            wanted |= strcmp(argv[a], cases[i].name) == 0;
        }
        if (!wanted)
        {
            continue;
        }
        fflush(0);
        pid_t pid = fork();
        if (pid == 0)
        {
            alarm(60);
            cases[i].run();
            printf("  %s: %d checks, %d failed\n", cases[i].name, checks, failed);
            fflush(0);
            _exit(failed ? 1 : 0);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("  FAIL %s (status %d)\n", cases[i].name, status);
            total_failed++;
        }
    }
    printf("keyboard-leds host check: %d cases failed\n", total_failed);
    return total_failed ? 1 : 0;
}
