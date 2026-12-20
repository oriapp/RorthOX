/*
 * Host check of the Ctrl keys in the real kernel/keyboard/classic.c (scripts/tests/keyboard-ctrl.sh): the registered
 * IRQ1 handler gets the bytes a keyboard sends, a stand-in for the keyboard owner of the console on the screen is
 * the process Ctrl+C may end, and the keys the driver queues and the processes it asks the kernel to kill are
 * compared with what these tables say. The tables share nothing with the driver.
 *
 *   letters  Ctrl+A to Ctrl+Z give 1 to 26 with the left or the right Ctrl, with Shift held and with Caps Lock on
 *            too (H, I, M and J are 8, 9, 13 and 10); C is the exception below
 *   others   every other make and break byte, and E0 plus every byte, with either Ctrl down give no key and end
 *            nobody; a letter after Ctrl is let go is the plain letter again
 *   ctrl-c   with a keyboard owner that doesn't lead its console, Ctrl+C asks for that process to be killed, once
 *            per press, however long C is held (the typematic makes of C 1D 2E 2E 2E ...), and queues no key; with
 *            a console's shell as owner it queues 3 and kills nobody; with no owner it does nothing
 *   sides    the right Ctrl (E0 1D, E0 9D) is a Ctrl of its own: the left one let go with the right held is still
 *            Ctrl, and one let go of last ends it
 *   pause    Pause (E1 1D 45 E1 9D C5) and QEMU's Ctrl+Pause (1D E0 46 E0 C6 9D) leave Ctrl up
 * Prints "keyboard-ctrl host check: <failed> of <checks> checks failed".
 */
#include <stdint.h>
#include <stddef.h>
#include "keyboard/classic.c"
#include "host.h"

// The checked variant of snprintf (kernel/string/string.c brings one that calls itself)
int __snprintf_chk(char *str, unsigned long size, int flag, unsigned long slen, const char *format, ...);
#define host_snprintf(str, size, ...) __snprintf_chk((str), (size), 0, (size), __VA_ARGS__)

static int checks, failed;
static struct keyboard *device;
static INTERRUPT_CALLBACK_FUNCTION irq;
static int input;

// What the driver did since the last clear: the keys it queued and the processes it asked to kill
#define LOG 64
static int keys[LOG], key_count;
static struct process *killed[LOG];
static int killers[LOG], kill_count;
// The keyboard owner of the console on the screen: one that may be killed, one that leads its console
static struct process plain, leader;
static struct process *owner;

unsigned char insb(unsigned short port)
{
    return port == 0x64 ? 0 : input;
}
void outb(unsigned short port, unsigned char val)
{
}
uint32_t pit_get_ticks(void)
{
    return 0;
}
int idt_register_interrupt_callback(int vector, INTERRUPT_CALLBACK_FUNCTION callback)
{
    irq = callback;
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
    if (key_count < LOG)
        keys[key_count] = key;
    key_count++;
}
void console_show(int console)
{
}
struct process *process_current(void)
{
    return owner;
}
int process_kill(struct process *process, int killer_pid)
{
    if (kill_count < LOG)
    {
        killed[kill_count] = process;
        killers[kill_count] = killer_pid;
    }
    kill_count++;
    return 0;
}

static void send(int byte)
{
    input = byte;
    irq(0);
}

static void clear(void)
{
    key_count = 0;
    kill_count = 0;
}

// Every key up, Caps Lock off, Num Lock on, nothing logged: the driver's own start
static void reset(struct process *keyboard_owner)
{
    if (device->init())
    {
        printf("init failed\n");
        exit(2);
    }
    owner = keyboard_owner;
    clear();
}

static void fail(const char *name, const char *what)
{
    if (++failed <= 20)
        printf("FAIL %s: %s (keys %d:", name, what, key_count);
    if (failed <= 20)
    {
        for (int i = 0; i < key_count && i < 8; i++)
            printf(" %#x", keys[i]);
        printf(", kills %d)\n", kill_count);
    }
}

// The log holds exactly <n> keys, <want>, and <kills> kills of <target> by the keyboard
static void expect(const char *name, const int *want, int n, int kills, struct process *target)
{
    checks++;
    int ok = key_count == n && kill_count == kills;
    for (int i = 0; ok && i < n; i++)
        ok = keys[i] == want[i];
    for (int i = 0; ok && i < kills; i++)
        ok = killed[i] == target && killers[i] == KILL_FROM_KEYBOARD;
    if (!ok)
        fail(name, "wrong keys or kills");
}

#define BYTES(...) ((const int[]){__VA_ARGS__}), (int)(sizeof((const int[]){__VA_ARGS__}) / sizeof(int))
#define KEYS(...) ((const int[]){__VA_ARGS__}), (int)(sizeof((const int[]){__VA_ARGS__}) / sizeof(int))
#define NOTHING ((const int *)0), 0

// A sequence of bytes after a fresh start with the given owner
static void sequence(const char *name, struct process *keyboard_owner, const int *bytes, int n, const int *want,
                     int nwant, int kills)
{
    reset(keyboard_owner);
    for (int i = 0; i < n; i++)
        send(bytes[i]);
    expect(name, want, nwant, kills, keyboard_owner);
}

// The make codes of the letters, from the keyboard layout (not from the driver's table)
// clang-format off
static const int letter_code[26] = {
    0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
    0x31, 0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c,
};
// clang-format on
static int letter_of(int code)
{
    for (int i = 0; i < 26; i++)
        if (letter_code[i] == code)
            return i;
    return -1;
}

static void letters(void)
{
    // Shift held, Caps Lock on: neither changes a control code
    for (int state = 0; state < 4; state++)
        for (int right = 0; right < 2; right++)
            for (int i = 0; i < 26; i++)
            {
                if (i == 2)
                    continue; // Ctrl+C
                reset(&plain);
                if (state & 1)
                    send(0x2a); // left Shift
                if (state & 2)
                {
                    send(0x3a);
                    send(0xba); // Caps Lock on
                }
                if (right)
                    send(0xe0);
                send(0x1d);
                send(letter_code[i]);
                send(letter_code[i] | 0x80);
                int want = i + 1;
                char name[80];
                host_snprintf(name, sizeof(name), "Ctrl+%c state %d side %d", 'A' + i, state, right);
                expect(name, KEYS(want), 0, 0);
                // Let go: the letter is a letter again
                if (right)
                    send(0xe0);
                send(0x9d);
                send(0xaa);
                clear();
                send(letter_code[i]);
                send(letter_code[i] | 0x80);
                int plain_letter = 'a' + i - (state & 2 ? 32 : 0);
                expect("letter after Ctrl", KEYS(plain_letter), 0, 0);
            }
    // The four that are keys of their own
    static const struct
    {
        int code, key;
    } own[] = {{0x23, 8}, {0x17, 9}, {0x32, 13}, {0x24, 10}};
    for (unsigned i = 0; i < sizeof(own) / sizeof(own[0]); i++)
        sequence("Ctrl+H, I, M, J", &plain, BYTES(0x1d, own[i].code, own[i].code | 0x80, 0x9d), KEYS(own[i].key), 0);
}

// Any byte with Ctrl down but a letter's make: no key, nobody ended
static void others(void)
{
    for (int right = 0; right < 2; right++)
        for (int prefix = 0; prefix < 2; prefix++)
            for (int code = 0; code < 256; code++)
            {
                // Ctrl's own bytes, the escape bytes and the acknowledgements of the LED commands are no keys
                if (code == 0x1d || code == 0x9d || code == 0xe0 || code == 0xe1 || code == 0xfa || code == 0xfe)
                    continue;
                reset(&plain);
                if (right)
                    send(0xe0);
                send(0x1d);
                clear();
                if (prefix)
                    send(0xe0);
                send(code);
                if (!prefix && code < 0x80 && letter_of(code) >= 0)
                {
                    if (letter_of(code) == 2)
                        expect("Ctrl+C", NOTHING, 1, &plain);
                    else
                        expect("a letter", KEYS(letter_of(code) + 1), 0, 0);
                }
                else
                    expect("a non-letter with Ctrl", NOTHING, 0, 0);
            }
}

static void ctrl_c(void)
{
    // One press, either side: one kill of the owner, no key
    sequence("Ctrl+C", &plain, BYTES(0x1d, 0x2e, 0xae, 0x9d), NOTHING, 1);
    sequence("right Ctrl+C", &plain, BYTES(0xe0, 0x1d, 0x2e, 0xae, 0xe0, 0x9d), NOTHING, 1);
    // Held: the makes repeat, one kill all the same
    sequence("held Ctrl+C", &plain, BYTES(0x1d, 0x2e, 0x2e, 0x2e, 0x2e, 0xae, 0x9d), NOTHING, 1);
    sequence("held Ctrl+C, odd repeats", &plain, BYTES(0x1d, 0x2e, 0x2e, 0x2e, 0xae, 0x9d), NOTHING, 1);
    sequence("held with the right Ctrl", &plain, BYTES(0xe0, 0x1d, 0x2e, 0x2e, 0x2e, 0xae, 0xe0, 0x9d), NOTHING, 1);
    // The break of C ends the press: the next make is a new press
    sequence("two presses", &plain, BYTES(0x1d, 0x2e, 0x2e, 0xae, 0x2e, 0x2e, 0x2e, 0xae, 0x9d), NOTHING, 2);
    sequence("three presses, Ctrl held", &plain, BYTES(0x1d, 0x2e, 0xae, 0x2e, 0xae, 0x2e, 0xae, 0x9d), NOTHING, 3);
    // Ctrl let go and pressed again between two presses
    sequence("Ctrl let go between", &plain, BYTES(0x1d, 0x2e, 0xae, 0x9d, 0x1d, 0x2e, 0xae, 0x9d), NOTHING, 2);
    // With a console's shell, Ctrl+C is the key 3 (once per press), and nobody is killed
    sequence("shell: Ctrl+C", &leader, BYTES(0x1d, 0x2e, 0xae, 0x9d), KEYS(3), 0);
    sequence("shell: held Ctrl+C", &leader, BYTES(0x1d, 0x2e, 0x2e, 0x2e, 0xae, 0x9d), KEYS(3), 0);
    sequence("shell: two presses", &leader, BYTES(0xe0, 0x1d, 0x2e, 0xae, 0x2e, 0xae, 0xe0, 0x9d), KEYS(3, 3), 0);
    // With nobody to end, nothing at all
    sequence("no owner: Ctrl+C", 0, BYTES(0x1d, 0x2e, 0x2e, 0xae, 0x9d), NOTHING, 0);
    reset(0);
    for (int i = 0; i < 2; i++)
    {
        send(0x1d);
        send(0x2e);
        send(0xae);
        send(0x9d);
    }
    expect("no owner, twice", NOTHING, 0, 0);
    // Without Ctrl, C is a letter, held or not, and the press before Ctrl doesn't count
    sequence("plain c", &plain, BYTES(0x2e, 0x2e, 0xae), KEYS('c', 'c'), 0);
    sequence("c after Ctrl+C", &plain, BYTES(0x1d, 0x2e, 0xae, 0x9d, 0x2e, 0xae), KEYS('c'), 1);
    // Shift and Caps Lock don't matter to Ctrl+C
    sequence("Shift+Ctrl+C", &plain, BYTES(0x2a, 0x1d, 0x2e, 0xae, 0x9d, 0xaa), NOTHING, 1);
    sequence("Caps Lock, Ctrl+C", &plain, BYTES(0x3a, 0xba, 0x1d, 0x2e, 0xae, 0x9d), NOTHING, 1);
}

static void sides(void)
{
    // The left Ctrl let go, the right held: still Ctrl; both let go: a letter
    sequence("left let go, right held", &plain, BYTES(0x1d, 0xe0, 0x1d, 0x9d, 0x1e, 0x9e, 0x2e, 0xae),
             KEYS(1), 1);
    sequence("right let go, left held", &plain, BYTES(0xe0, 0x1d, 0x1d, 0xe0, 0x9d, 0x1e, 0x9e, 0x2e, 0xae),
             KEYS(1), 1);
    sequence("both let go", &plain, BYTES(0x1d, 0xe0, 0x1d, 0x9d, 0xe0, 0x9d, 0x1e, 0x9e, 0x2e, 0xae),
             KEYS('a', 'c'), 0);
    // A plain 9D or E0 9D with no Ctrl down changes nothing
    sequence("breaks with no Ctrl", &plain, BYTES(0x9d, 0xe0, 0x9d, 0x1e, 0x9e), KEYS('a'), 0);
    // E0 1D doesn't reach the left Ctrl: it is released by E0 9D, not by 9D
    sequence("right Ctrl, plain 9D", &plain, BYTES(0xe0, 0x1d, 0x9d, 0x1e, 0x9e, 0xe0, 0x9d, 0x1e, 0x9e),
             KEYS(1, 'a'), 0);
    // The fake shifts of Print Screen around a right Ctrl change no Ctrl state
    sequence("fake shifts and Ctrl", &plain, BYTES(0xe0, 0x1d, 0xe0, 0x2a, 0xe0, 0xaa, 0x1e, 0x9e, 0xe0, 0x9d),
             KEYS(1), 0);
}

static void pause_keys(void)
{
    // Pause: E1 1D 45 E1 9D C5, and QEMU's Ctrl+Pause: the Ctrl state ends where it began (up)
    sequence("Pause, then c", &plain, BYTES(0xe1, 0x1d, 0x45, 0xe1, 0x9d, 0xc5, 0x2e, 0xae), KEYS('c'), 0);
    sequence("Pause, then a", &plain, BYTES(0xe1, 0x1d, 0x45, 0xe1, 0x9d, 0xc5, 0x1e, 0x9e), KEYS('a'), 0);
    sequence("ctrl-pause, then c", &plain, BYTES(0x1d, 0xe0, 0x46, 0xe0, 0xc6, 0x9d, 0x2e, 0xae), KEYS('c'), 0);
    sequence("ctrl-pause, then a", &plain, BYTES(0x1d, 0xe0, 0x46, 0xe0, 0xc6, 0x9d, 0x1e, 0x9e), KEYS('a'), 0);
    // Ctrl is down for the Pause key's bytes: it stays down after them (the E1 bytes don't release it)
    sequence("Ctrl, Pause, Ctrl+A", &plain, BYTES(0x1d, 0xe1, 0x1d, 0x45, 0xe1, 0x9d, 0xc5, 0x1e, 0x9e, 0x9d),
             KEYS(1), 0);
}

int main(void)
{
    device = classic_init();
    if (!device || !device->init)
    {
        printf("no keyboard\n");
        return 2;
    }
    leader.console_leader = 1;
    reset(0);
    if (!irq)
    {
        printf("no IRQ1 handler\n");
        return 2;
    }
    letters();
    printf("keyboard-ctrl: Ctrl+letters give 1-26, with either Ctrl, Shift and Caps Lock\n");
    others();
    printf("keyboard-ctrl: every other byte with Ctrl down gives no key\n");
    ctrl_c();
    printf("keyboard-ctrl: Ctrl+C kills the owner once per press, gives a shell 3, a held key repeats\n");
    sides();
    printf("keyboard-ctrl: left and right Ctrl are two keys\n");
    pause_keys();
    printf("keyboard-ctrl: Pause and Ctrl+Pause leave Ctrl up\n");
    printf("keyboard-ctrl host check: %d of %d checks failed\n", failed, checks);
    fflush(0);
    return failed != 0;
}
