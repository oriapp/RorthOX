/* Exercise the registered IRQ handler, not its lookup implementation. Expected keys are
 * independent of the driver's tables. ASan checks every input byte in every modifier state.
 * The handler never switches the page directory or segments itself (interrupt_handler does,
 * and only for an IRQ from ring 3): no kernel_page or task_page call on any byte. */
#include <stdint.h>
#include <stddef.h>
#include "keyboard/classic.c"
#include "host.h"

static const uint8_t regular[256] = {
    [0x01] = 0x1b,
    [0x02] = '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0x08, '\t',
    [0x10] = 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0x0d,
    [0x1e] = 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    [0x2b] = '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
};
static const uint8_t shifted[256] = {
    [0x01] = 0x1b,
    [0x02] = '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0x08, '\t',
    [0x10] = 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0x0d,
    [0x1e] = 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    [0x2b] = '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
};
/* Makes after E0. Breaks (second byte | 0x80) give nothing. */
static const int extended_keys[256] = {
    [0x1c] = 0x0d, [0x35] = '/',
    [0x48] = RORTHOX_KEY_UP, [0x50] = RORTHOX_KEY_DOWN, [0x4b] = RORTHOX_KEY_LEFT, [0x4d] = RORTHOX_KEY_RIGHT,
    [0x47] = RORTHOX_KEY_HOME, [0x4f] = RORTHOX_KEY_END, [0x52] = RORTHOX_KEY_INSERT, [0x53] = RORTHOX_KEY_DELETE,
    [0x49] = RORTHOX_KEY_PAGE_UP, [0x51] = RORTHOX_KEY_PAGE_DOWN,
};
/* Keypad 7 8 9 4 5 6 1 2 3 0 . with Num Lock off: the navigation keys; 5 gives nothing. */
static const int keypad_nav[256] = {
    [0x47] = RORTHOX_KEY_HOME,
    [0x48] = RORTHOX_KEY_UP,
    [0x49] = RORTHOX_KEY_PAGE_UP,
    [0x4b] = RORTHOX_KEY_LEFT,
    [0x4d] = RORTHOX_KEY_RIGHT,
    [0x4f] = RORTHOX_KEY_END,
    [0x50] = RORTHOX_KEY_DOWN,
    [0x51] = RORTHOX_KEY_PAGE_DOWN,
    [0x52] = RORTHOX_KEY_INSERT,
    [0x53] = RORTHOX_KEY_DELETE,
};
/* Keypad 7 8 9 4 5 6 1 2 3 0 . (unprefixed 47-53 except 4A and 4E): these follow Num Lock. */
static int is_keypad_key(int code)
{
    return code >= 0x47 && code <= 0x53 && code != 0x4a && code != 0x4e;
}

static int checks, failed, input, reads, pushed, value;
static int model_caps, model_caps_down, model_left, model_right, model_extended;
static int model_numlock = 1, model_numlock_down, model_pause;
/* Left and right Alt; with either down, F1-F4 (3B-3E) show console 0-3 */
static int model_lalt, model_ralt;
/* Left and right Ctrl; with either down only letters give a key, their control code 1-26 */
static int model_lctrl, model_rctrl;
/* console_show calls for the last byte, and the console of the last one */
static int shows, shown;
static struct keyboard *device;
static INTERRUPT_CALLBACK_FUNCTION irq;

static void expect(int ok, const char *what, int code, int got, int want)
{
    checks++;
    if (!ok && ++failed <= 20)
        printf("FAIL %s: code=%02x caps=%d left=%d right=%d num=%d got=%02x want=%02x\n",
               what, code, model_caps, model_left, model_right, model_numlock, got, want);
}

unsigned char insb(unsigned short port)
{
    if (port == 0x64)
        return 0; /* controller status: input buffer empty, the LED bytes go out at once */
    expect(port == 0x60, "input port", input, port, 0x60);
    reads++;
    return input;
}
// Every port write: init enables the first PS/2 port (0x64 <- 0xAE) first; after that only the
// LED command 0xED and LED bytes (0-7) go to the keyboard (0x60). keyboard-leds checks their order.
static int outb_calls, outb_bad;
void outb(unsigned short port, unsigned char val)
{
    if (outb_calls++ == 0 ? port != 0x64 || val != 0xae : port != 0x60 || (val != 0xed && val > 7))
        outb_bad++;
}
uint32_t pit_get_ticks(void)
{
    return 0;
}
int idt_register_interrupt_callback(int vector, INTERRUPT_CALLBACK_FUNCTION callback)
{
    expect(vector == ISR_KEYBOARD_INTERRUPT, "IRQ1 vector", 0, vector, ISR_KEYBOARD_INTERRUPT);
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
// Everything pushed since the last log_clear(), for the whole-sequence checks.
static int log_keys[32], log_count;
static void log_clear(void) { log_count = 0; }
void keyboard_push(uint16_t key)
{
    pushed++;
    value = key;
    if (log_count < 32)
        log_keys[log_count] = key;
    log_count++;
}
// The IRQ1 callback must leave both to interrupt_handler.
static int page_switches;
void kernel_page() { page_switches++; }
int task_page() { page_switches++; return 0; }
// Alt+F1 to Alt+F4 (kernel/task/process.c)
void console_show(int console)
{
    shows++;
    shown = console;
}
// Ctrl+C ends the keyboard owner unless it leads its console: here nobody has the keys, so it does
// nothing (the QEMU test kill.sh covers the owners).
struct process *process_current(void)
{
    return NULL;
}
int process_kill(struct process *process, int killer_pid)
{
    expect(0, "process_kill with no keyboard owner", 0x2e, 1, 0);
    return 0;
}

static void send(int code)
{
    int want = 0;
    int want_show = -1;
    if (code == 0xfa || code == 0xfe)
        ; /* ACK and RESEND of the LED command: no key, and an E0 or E1 before them still waits */
    else if (model_pause)
        model_pause--; /* E1 drops the two bytes after it */
    else if (model_extended)
    {
        model_extended = 0;
        if (code == 0x38)
            model_ralt = 1; /* right Alt */
        else if (code == 0xb8)
            model_ralt = 0;
        else if (code == 0x1d)
            model_rctrl = 1; /* right Ctrl */
        else if (code == 0x9d)
            model_rctrl = 0;
        else if (!(code & 0x80) && !model_lctrl && !model_rctrl)
            want = extended_keys[code];
    }
    else if (code == 0xe0)
        model_extended = 1;
    else if (code == 0xe1)
        model_pause = 2;
    else
    {
        if (code == 0x3a)
        {
            if (!model_caps_down)
                model_caps = !model_caps; /* a held key repeats its make */
            model_caps_down = 1;
        }
        if (code == 0xba)
            model_caps_down = 0;
        if (code == 0x2a) model_left = 1;
        if (code == 0xaa) model_left = 0;
        if (code == 0x36) model_right = 1;
        if (code == 0xb6) model_right = 0;
        if (code == 0x45)
        {
            if (!model_numlock_down) model_numlock = !model_numlock;
            model_numlock_down = 1;
        }
        if (code == 0xc5) model_numlock_down = 0;
        if (code == 0x38)
            model_lalt = 1;
        if (code == 0xb8)
            model_lalt = 0;
        if (code == 0x1d)
            model_lctrl = 1;
        if (code == 0x9d)
            model_lctrl = 0;
        int shift = model_left || model_right;
        want = shift ? shifted[code] : regular[code];
        if (regular[code] >= 'a' && regular[code] <= 'z')
            want = regular[code] - ((shift != model_caps) ? 32 : 0);
        if (!model_numlock && is_keypad_key(code))
            want = keypad_nav[code];
        /* Ctrl+letter is its control code, Ctrl+C (with nobody to end) and any other key nothing */
        if (model_lctrl || model_rctrl)
            want = regular[code] >= 'a' && regular[code] <= 'z' && code != 0x2e ? regular[code] - 'a' + 1 : 0;
        /* F1-F4 give no key; with Alt they show a console */
        if ((model_lalt || model_ralt) && code >= 0x3b && code <= 0x3e)
            want_show = code - 0x3b;
    }
    input = code;
    reads = pushed = value = page_switches = shows = 0;
    shown = -1;
    irq(NULL); /* the driver doesn't read the frame */
    expect(reads == 1, "one port read", code, reads, 1);
    expect(page_switches == 0, "no kernel_page/task_page", code, page_switches, 0);
    expect(pushed == (want != 0), "push count", code, pushed, want != 0);
    expect(value == want, "key", code, value, want);
    expect(shows == (want_show >= 0) && shown == want_show, "console shown", code, shown, want_show);
    int caps = keyboard_get_capslock(device);
    expect(caps == model_caps, "caps state", code, caps, model_caps);
}

/* Release both shifts, both Ctrls and Num Lock, set Caps, then put Num Lock in the wanted state with a full press. */
static void reset(int caps, int num)
{
    send(0xaa);
    send(0xb6);
    send(0x9d);
    send(0xe0);
    send(0x9d);
    send(0xc5);
    send(0xba);
    keyboard_set_capslock(device, caps);
    model_caps = caps;
    if (model_numlock != num)
    {
        send(0x45);
        send(0xc5);
    }
}

int main(void)
{
    device = classic_init();
    if (!device || !device->init || device->init() || !irq)
        return 2;
    /* Num Lock is on after init: the model starts on, so keypad 1 must give '1'. */
    send(0x4f); send(0xcf);

    for (int num = 0; num < 2; num++)
        for (int caps = 0; caps < 2; caps++)
            for (int shifts = 0; shifts < 4; shifts++)
                for (int code = 0; code < 256; code++)
                {
                    // Reset through real release events; no dependency on private modifier fields.
                    reset(caps, num);
                    if (shifts & 1) send(0x2a);
                    if (shifts & 2) send(0x36);
                    send(code);
                    // Pin the resulting held/caps/Num Lock state, including both-shift release ordering.
                    send(0x1e);
                    send(0x9e);
                    send(0x4f);
                    send(0xcf);
                }
    printf("interrupt: all 256 values, Num Lock off/on, caps off/on, neither/left/right/both shifts\n");

    reset(0, 1);
    send(0x2a); send(0x2a); send(0x1e); // repeated make must not toggle Shift
    send(0x36); send(0xaa); send(0x1e); // right still held
    send(0xb6); send(0x1e);
    send(0x36); send(0x2a); send(0xb6); send(0x1e); // left still held
    send(0x3a); send(0xba); send(0x1e); // Caps+Shift is lowercase
    send(0xaa); send(0x1e); send(0x3a); send(0xba); send(0x1e);
    printf("interrupt: modifier transitions checked\n");

    /* Held Num Lock repeats its make: one toggle per press. A break alone changes nothing. */
    reset(0, 1);
    send(0x45); send(0x4f);
    send(0x45); send(0x4f);
    send(0x45); send(0x4f);
    expect(model_numlock == 0 && value == RORTHOX_KEY_END, "Num Lock held toggles once", 0x45, value, RORTHOX_KEY_END);
    send(0xc5); send(0xc5); send(0x4f);
    expect(value == RORTHOX_KEY_END, "Num Lock break does not toggle", 0xc5, value, RORTHOX_KEY_END);
    send(0x45); send(0xc5); send(0x4f);
    expect(value == '1', "Num Lock second press", 0x45, value, '1');
    printf("interrupt: Num Lock press cycles checked\n");

    /* Caps Lock and Scroll Lock toggle on the first make only: a typematic 3A 3A 3A BA is one
     * press. The state is read after every byte, so an odd count can't hide a toggle per make. */
    reset(0, 1);
    send(0x3a);
    expect(keyboard_get_capslock(device) == KEYBOARD_CAPS_LOCK_ON, "Caps Lock first make", 0x3a, 0, 1);
    send(0x3a);
    expect(keyboard_get_capslock(device) == KEYBOARD_CAPS_LOCK_ON, "Caps Lock repeat 1", 0x3a, 0, 1);
    send(0x3a);
    expect(keyboard_get_capslock(device) == KEYBOARD_CAPS_LOCK_ON, "Caps Lock repeat 2", 0x3a, 0, 1);
    send(0xba);
    send(0x1e);
    expect(value == 'A' && keyboard_get_capslock(device) == KEYBOARD_CAPS_LOCK_ON, "held Caps Lock is on", 0x1e, value, 'A');
    send(0x3a);
    send(0x3a);
    send(0xba);
    send(0x1e);
    expect(value == 'a' && keyboard_get_capslock(device) == KEYBOARD_CAPS_LOCK_OFF, "second press turns it off", 0x1e, value, 'a');
    /* A break alone changes nothing. */
    send(0xba);
    send(0xba);
    send(0x1e);
    expect(value == 'a', "Caps Lock break does not toggle", 0xba, value, 'a');
    /* Scroll Lock gives no key and changes none of the others, held or not. */
    for (int num = 0; num < 2; num++)
    {
        reset(1, num);
        log_clear();
        send(0x46);
        send(0x46);
        send(0x46);
        send(0xc6);
        send(0x46);
        send(0xc6);
        expect(log_count == 0 && keyboard_get_capslock(device) == KEYBOARD_CAPS_LOCK_ON,
               "Scroll Lock gives no key and keeps Caps Lock", 0x46, log_count, 0);
        send(0x1e);
        expect(value == 'A', "letter after Scroll Lock", 0x1e, value, 'A');
        send(0x4f);
        expect(value == (num ? '1' : RORTHOX_KEY_END), "keypad after Scroll Lock", 0x4f, value, num ? '1' : RORTHOX_KEY_END);
    }
    printf("interrupt: Caps Lock and Scroll Lock toggle once over typematic makes\n");

    /* Num Lock off: each keypad make is its navigation key, its break nothing, 5 nothing; Num
     * Lock on gives the digit. Shift, Caps Lock and a held make don't change it. */
    static const struct
    {
        int code;
        int key;
        int digit;
    } keypad[] = {
        {0x47, RORTHOX_KEY_HOME, '7'},
        {0x48, RORTHOX_KEY_UP, '8'},
        {0x49, RORTHOX_KEY_PAGE_UP, '9'},
        {0x4b, RORTHOX_KEY_LEFT, '4'},
        {0x4c, 0, '5'},
        {0x4d, RORTHOX_KEY_RIGHT, '6'},
        {0x4f, RORTHOX_KEY_END, '1'},
        {0x50, RORTHOX_KEY_DOWN, '2'},
        {0x51, RORTHOX_KEY_PAGE_DOWN, '3'},
        {0x52, RORTHOX_KEY_INSERT, '0'},
        {0x53, RORTHOX_KEY_DELETE, '.'},
    };
    for (int shifts = 0; shifts < 2; shifts++)
        for (int caps = 0; caps < 2; caps++)
            for (unsigned k = 0; k < sizeof(keypad) / sizeof(keypad[0]); k++)
            {
                reset(caps, 0);
                if (shifts)
                    send(0x2a);
                log_clear();
                send(keypad[k].code);
                send(keypad[k].code); /* typematic repeat */
                send(keypad[k].code | 0x80);
                int want_count = keypad[k].key ? 2 : 0;
                expect(log_count == want_count && (!want_count || (log_keys[0] == keypad[k].key && log_keys[1] == keypad[k].key)),
                       "Num Lock off keypad key", keypad[k].code, log_count ? log_keys[0] : 0, keypad[k].key);
                if (shifts)
                    send(0xaa);
                reset(caps, 1);
                if (shifts)
                    send(0x2a);
                log_clear();
                send(keypad[k].code);
                send(keypad[k].code | 0x80);
                expect(log_count == 1 && log_keys[0] == keypad[k].digit, "Num Lock on keypad key", keypad[k].code,
                       log_count ? log_keys[0] : 0, keypad[k].digit);
                if (shifts)
                    send(0xaa);
            }
    /* The other keypad keys are the same in both states. */
    for (int num = 0; num < 2; num++)
    {
        reset(0, num);
        log_clear();
        send(0x4a);
        send(0x4e);
        send(0x37);
        send(0xe0);
        send(0x35);
        send(0xe0);
        send(0x1c);
        const int same[] = {'-', '+', '*', '/', 0x0d};
        int ok = log_count == 5;
        for (int i = 0; ok && i < 5; i++)
            ok = log_keys[i] == same[i];
        expect(ok, "keypad - + * / Enter in both Num Lock states", num, log_count, 5);
    }
    printf("interrupt: keypad keys give the navigation keys with Num Lock off, digits with it on\n");

    /* Pause: E1 1D 45 E1 9D C5 changes no state, in both Num Lock states. */
    for (int num = 0; num < 2; num++)
    {
        reset(0, num);
        const int pause[] = {0xe1, 0x1d, 0x45, 0xe1, 0x9d, 0xc5};
        for (int i = 0; i < 6; i++)
            send(pause[i]);
        send(0x4f);
        expect(value == (num ? '1' : RORTHOX_KEY_END), "keypad after Pause", 0x4f, value, num ? '1' : RORTHOX_KEY_END);
        send(0x1e);
        expect(value == 'a', "letter after Pause", 0x1e, value, 'a');
    }
    printf("interrupt: Pause checked\n");

    for (int num = 0; num < 2; num++)
        for (int caps = 0; caps < 2; caps++)
            for (int shifts = 0; shifts < 4; shifts++)
                for (int code = 0; code < 256; code++)
                {
                    reset(caps, num);
                    if (shifts & 1) send(0x2a);
                    if (shifts & 2) send(0x36);
                    send(0xe0); send(code);
                    // Fake shifts and releases must preserve each held key independently.
                    send(0x1e);
                    send(0xaa); send(0x1e);
                    send(0xb6); send(0x1e);
                    send(0x4f); send(0xcf);
                }
    printf("interrupt: E0 plus all 256 values in every Num Lock/Caps/Shift state checked\n");

    const int navigation[] = {0x48, 0x50, 0x4b, 0x4d, 0x47, 0x4f, 0x52, 0x53, 0x49, 0x51};
    for (int num = 0; num < 2; num++)
    {
        reset(0, num);
        for (int i = 0; i < 10; i++)
        {
            send(0xe0); send(navigation[i]);
            expect(value >= RORTHOX_KEY_UP && value <= RORTHOX_KEY_PAGE_DOWN, "navigation key value",
                   navigation[i], value, extended_keys[navigation[i]]);
            send(0xe0); send(navigation[i] | 0x80);
        }
    }
    printf("interrupt: E0 navigation keys give their key values, breaks give nothing\n");

    /* Whole sequences a real keyboard sends (QEMU sends none of the fake shifts or a cut-off
     * Pause): only the listed keys come out, and held Shift and Num Lock are what they were. */
    static const struct
    {
        const char *name;
        int num, bytes[24], nbytes, want[4], nwant;
    } sequences[] = {
        {"Up with Num Lock fake shifts, then a", 1,
         {0xe0, 0x2a, 0xe0, 0x48, 0xe0, 0xc8, 0xe0, 0xaa, 0x1e, 0x9e}, 10, {RORTHOX_KEY_UP, 'a'}, 2},
        {"left Shift held, Up with fake shift release/press", 0,
         {0x2a, 0xe0, 0xaa, 0xe0, 0x48, 0xe0, 0xc8, 0xe0, 0x2a, 0x1e, 0x9e, 0xaa, 0x1e, 0x9e}, 14,
         {RORTHOX_KEY_UP, 'A', 'a'}, 3},
        {"right Shift held, End with fake shifts", 0,
         {0x36, 0xe0, 0xb6, 0xe0, 0x4f, 0xe0, 0xcf, 0xe0, 0x36, 0x1e, 0x9e, 0xb6, 0x1e, 0x9e}, 14,
         {RORTHOX_KEY_END, 'A', 'a'}, 3},
        {"both Shifts held, Home with both fake shifts", 0,
         {0x2a, 0x36, 0xe0, 0xaa, 0xe0, 0xb6, 0xe0, 0x47, 0xe0, 0xc7, 0xe0, 0x36, 0xe0, 0x2a, 0x1e, 0x9e,
          0xaa, 0x1e, 0x9e, 0xb6, 0x1e, 0x9e}, 22, {RORTHOX_KEY_HOME, 'A', 'A', 'a'}, 4},
        {"left Shift held, keypad / with fake shifts", 1,
         {0x2a, 0xe0, 0xaa, 0xe0, 0x35, 0xe0, 0xb5, 0xe0, 0x2a, 0x1e, 0x9e, 0xaa}, 12, {'/', 'A'}, 2},
        {"Print Screen make and break, then keypad 1 and a", 1,
         {0xe0, 0x2a, 0xe0, 0x37, 0xe0, 0xb7, 0xe0, 0xaa, 0x4f, 0xcf, 0x1e, 0x9e}, 12, {'1', 'a'}, 2},
        {"Shift+Print Screen, then a", 1,
         {0x2a, 0xe0, 0x37, 0xe0, 0xb7, 0x1e, 0x9e, 0xaa, 0x1e}, 9, {'A', 'a'}, 2},
        {"Alt+Print Screen (QEMU's fake Alt), then a", 1,
         {0xb8, 0x38, 0x54, 0xd4, 0xb8, 0x38, 0x1e}, 7, {'a'}, 1},
        {"Ctrl+Pause, then keypad 1", 1,
         {0x1d, 0xe0, 0x46, 0xe0, 0xc6, 0x9d, 0x4f}, 7, {'1'}, 1},
        {"Pause cut off after 1D, then a, a", 1,
         {0xe1, 0x1d, 0x1e, 0x9e, 0x1e}, 5, {'a'}, 1},
        {"Pause cut off after 45, then keypad 1", 1,
         {0xe1, 0x1d, 0x45, 0x4f}, 4, {'1'}, 1},
        {"Pause in the byte after E0, then keypad 1", 1,
         {0xe0, 0xe1, 0x4f}, 3, {'1'}, 1},
    };
    for (unsigned s = 0; s < sizeof(sequences) / sizeof(sequences[0]); s++)
    {
        reset(0, sequences[s].num);
        log_clear();
        for (int i = 0; i < sequences[s].nbytes; i++)
            send(sequences[s].bytes[i]);
        int ok = log_count == sequences[s].nwant;
        for (int i = 0; ok && i < log_count; i++)
            ok = log_keys[i] == sequences[s].want[i];
        expect(ok, sequences[s].name, s, log_count, sequences[s].nwant);
    }
    printf("interrupt: fake shifts, Print Screen, Ctrl+Pause and cut-off Pause sequences checked\n");

    /* Alt+F1 to Alt+F4: QEMU's sendkey bytes (alt-f1..f4, alt_r-f2, ctrl-alt-f2) and what a
     * person can do on a real keyboard (a held F-key repeats, keys let go in any order). Each
     * byte's console_show calls are checked by send(); here the console each sequence ends on and
     * that no key came out. */
    static const struct
    {
        const char *name;
        int bytes[12], nbytes, shows, last;
    } alt_sequences[] = {
        {"alt-f1", {0x38, 0x3b, 0xbb, 0xb8}, 4, 1, 0},
        {"alt-f2", {0x38, 0x3c, 0xbc, 0xb8}, 4, 1, 1},
        {"alt-f3", {0x38, 0x3d, 0xbd, 0xb8}, 4, 1, 2},
        {"alt-f4", {0x38, 0x3e, 0xbe, 0xb8}, 4, 1, 3},
        {"alt_r-f2", {0xe0, 0x38, 0x3c, 0xbc, 0xe0, 0xb8}, 6, 1, 1},
        {"ctrl-alt-f2", {0x1d, 0x38, 0x3c, 0xbc, 0xb8, 0x9d}, 6, 1, 1},
        {"Ctrl+right Alt+F3", {0xe0, 0x1d, 0xe0, 0x38, 0x3d, 0xbd, 0xe0, 0xb8, 0xe0, 0x9d}, 10, 1, 2},
        {"Alt held, F2 repeats", {0x38, 0x3c, 0x3c, 0x3c, 0xbc, 0xb8}, 6, 3, 1},
        {"Alt let go before F1", {0x38, 0x3b, 0xb8, 0xbb}, 4, 1, 0},
        {"F2 without Alt", {0x3c, 0xbc}, 2, 0, -1},
        {"Alt let go, then F2", {0x38, 0xb8, 0x3c, 0xbc}, 4, 0, -1},
        {"right Alt let go, then F2", {0xe0, 0x38, 0xe0, 0xb8, 0x3c, 0xbc}, 6, 0, -1},
        {"both Alts, right let go, F4", {0x38, 0xe0, 0x38, 0xe0, 0xb8, 0x3e, 0xbe, 0xb8}, 8, 1, 3},
        {"Alt with F5 and F1 break only", {0x38, 0x3f, 0xbf, 0xbb, 0xb8}, 5, 0, -1},
        {"Alt with E0 3B", {0x38, 0xe0, 0x3b, 0xe0, 0xbb, 0xb8}, 6, 0, -1},
        {"Alt+Shift+F1", {0x38, 0x2a, 0x3b, 0xbb, 0xaa, 0xb8}, 6, 1, 0},
    };
    for (unsigned s = 0; s < sizeof(alt_sequences) / sizeof(alt_sequences[0]); s++)
    {
        reset(0, 1);
        /* Both Alts up, whatever came before */
        send(0xb8);
        send(0xe0);
        send(0xb8);
        log_clear();
        int total = 0, last = -1;
        for (int i = 0; i < alt_sequences[s].nbytes; i++)
        {
            send(alt_sequences[s].bytes[i]);
            total += shows;
            if (shows)
                last = shown;
        }
        expect(total == alt_sequences[s].shows && last == alt_sequences[s].last && log_count == 0,
               alt_sequences[s].name, s, total, alt_sequences[s].shows);
        /* A letter afterwards is still the plain letter */
        send(0x1e);
        expect(value == 'a', "letter after an Alt sequence", s, value, 'a');
    }
    printf("interrupt: Alt+F1 to Alt+F4 show consoles 1 to 4 with either Alt, Ctrl too, and give no key\n");

    expect(outb_calls >= 2 && !outb_bad, "port enable command, then only LED commands", 0, outb_calls, 2);
    printf("ports: init wrote 0xAE to 0x64 first, then only LED commands and LED bytes to 0x60\n");
    printf("keyboard-scancode host check: %d of %d checks failed\n", failed, checks);
    if (!failed) printf("keyboard-scancode host check: passed\n");
    fflush(0);
    return failed ? 1 : 0;
}
