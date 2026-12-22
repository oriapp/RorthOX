#include "classic.h"
#include "keyboard.h"
#include "io/io.h"
#include "kernel.h"
#include "interrupt/interrupt.h"
#include "task/task.h"
#include "task/process.h"
#include "status.h"
#include "include/kernel/time/pit.h"
#include <stdint.h>
#include <stddef.h>
#include "string/string.h"

#define CLASSIC_KEYBOARD_CAPSLOCK   0x3A
#define CLASSIC_KEYBOARD_CAPSLOCK_R 0xBA
#define CLASSIC_KEYBOARD_LSHIFT     0x2A
#define CLASSIC_KEYBOARD_LSHIFT_R   0xAA
#define CLASSIC_KEYBOARD_RSHIFT     0x36
#define CLASSIC_KEYBOARD_RSHIFT_R   0xB6
#define CLASSIC_KEYBOARD_NUMLOCK    0x45
#define CLASSIC_KEYBOARD_NUMLOCK_R  0xC5
#define CLASSIC_KEYBOARD_SCROLLLOCK 0x46
#define CLASSIC_KEYBOARD_SCROLLLOCK_R 0xC6
#define CLASSIC_KEYBOARD_EXTENDED   0xE0
#define CLASSIC_KEYBOARD_PAUSE      0xE1
// Left Alt; right Alt is the same pair after E0 (E0 38, E0 B8)
#define CLASSIC_KEYBOARD_ALT 0x38
#define CLASSIC_KEYBOARD_ALT_R 0xB8
// F1 to F4 (3B-3E): with either Alt down they show console 1 to 4
#define CLASSIC_KEYBOARD_F1 0x3B
#define CLASSIC_KEYBOARD_F4 0x3E
// Left Ctrl; right Ctrl is the same pair after E0 (E0 1D, E0 9D)
#define CLASSIC_KEYBOARD_CTRL 0x1D
#define CLASSIC_KEYBOARD_CTRL_R 0x9D
// The C key: with Ctrl down it ends the program that has the keys (Ctrl+C)
#define CLASSIC_KEYBOARD_C 0x2E
#define CLASSIC_KEYBOARD_C_R 0xAE
// What Ctrl+C gives a console leader (a shell), which it never ends: the control code of C
#define CLASSIC_KEYBOARD_CTRL_C_CODE 3

// Pause sends E1 1D 45 E1 9D C5 and no break. Each E1 drops the two bytes after it, so the 45
// inside never toggles Num Lock and a cut-off sequence loses at most two bytes.
#define CLASSIC_KEYBOARD_PAUSE_PAYLOAD 2

// The keypad sends the same make codes whatever the Num Lock state (47-53, no prefix); the driver
// keeps Num Lock itself. With Num Lock off the digits and the decimal point give the navigation
// keys of numlock_off_scancodes instead, while - and + (4A, 4E), * (37), / and Enter (E0 35, E0 1C)
// always work. Shift doesn't change this.
static const kybd_scancode regular_scancodes[] = {
  {0x01, 0x1B},
  /* Numerical keys */
  {0x02, '1'}, {0x03, '2'}, {0x04, '3'}, {0x05, '4'}, {0x06, '5'}, {0x07, '6'}, {0x08, '7'}, {0x09, '8'}, {0x0A, '9'}, {0x0B, '0'},
  /* Some characters after numerical keys */
  {0x0C, '-'}, {0x0D, '='}, {0x0E, '\b'}, {0x0F, '\t'},
  /* Alphabet! */
  {0x10, 'q'}, {0x11, 'w'}, {0x12, 'e'}, {0x13, 'r'}, {0x14, 't'}, {0x15, 'y'}, {0x16, 'u'}, {0x17, 'i'}, {0x18, 'o'}, {0x19, 'p'}, {0x1A, '['}, {0x1B, ']'}, {0x1C, 0x0D},
  {0x1E, 'a'}, {0x1F, 's'}, {0x20, 'd'}, {0x21, 'f'}, {0x22, 'g'}, {0x23, 'h'}, {0x24, 'j'}, {0x25, 'k'}, {0x26, 'l'}, {0x27, ';'}, {0x28, '\''}, {0x29, '`'},
  {0x2B, '\\'}, {0x2C, 'z'}, {0x2D, 'x'}, {0x2E, 'c'}, {0x2F, 'v'}, {0x30, 'b'}, {0x31, 'n'}, {0x32, 'm'}, {0x33, ','}, {0x34, '.'}, {0x35, '/'}, {0x37, '*'},
  {0x39, ' '}, {0x47, '7'}, {0x48, '8'}, {0x49, '9'}, {0x4A, '-'},
               {0x4B, '4'}, {0x4C, '5'}, {0x4D, '6'}, {0x4E, '+'},
               {0x4F, '1'}, {0x50, '2'}, {0x51, '3'},
               {0x52, '0'}, {0x53, '.'}, {0x00, '\0'}
};
static const kybd_scancode uppercase_scancodes[] = {
  {0x01, 0x1B},
  /* Numerical keys */
  {0x02, '1'}, {0x03, '2'}, {0x04, '3'}, {0x05, '4'}, {0x06, '5'}, {0x07, '6'}, {0x08, '7'}, {0x09, '8'}, {0x0A, '9'}, {0x0B, '0'},
  /* Some characters after numerical keys */
  {0x0C, '-'}, {0x0D, '='}, {0x0E, '\b'}, {0x0F, '\t'},
  /* Alphabet! */
  {0x10, 'Q'}, {0x11, 'W'}, {0x12, 'E'}, {0x13, 'R'}, {0x14, 'T'}, {0x15, 'Y'}, {0x16, 'U'}, {0x17, 'I'}, {0x18, 'O'}, {0x19, 'P'}, {0x1A, '['}, {0x1B, ']'}, {0x1C, 0x0D},
  {0x1E, 'A'}, {0x1F, 'S'}, {0x20, 'D'}, {0x21, 'F'}, {0x22, 'G'}, {0x23, 'H'}, {0x24, 'J'}, {0x25, 'K'}, {0x26, 'L'}, {0x27, ';'}, {0x28, '\''}, {0x29, '`'},
  {0x2B, '\\'}, {0x2C, 'Z'}, {0x2D, 'X'}, {0x2E, 'C'}, {0x2F, 'V'}, {0x30, 'B'}, {0x31, 'N'}, {0x32, 'M'}, {0x33, ','}, {0x34, '.'}, {0x35, '/'}, {0x37, '*'},
  {0x39, ' '}, {0x47, '7'}, {0x48, '8'}, {0x49, '9'}, {0x4A, '-'},
               {0x4B, '4'}, {0x4C, '5'}, {0x4D, '6'}, {0x4E, '+'},
               {0x4F, '1'}, {0x50, '2'}, {0x51, '3'},
               {0x52, '0'}, {0x53, '.'}, {0x00, '\0'}
};
static const kybd_scancode shift_modified_scancodes[] = {
  {0x01, 0x1B},
  /* Numerical keys */
  {0x02, '!'}, {0x03, '@'}, {0x04, '#'}, {0x05, '$'}, {0x06, '%'}, {0x07, '^'}, {0x08, '&'}, {0x09, '*'}, {0x0A, '('}, {0x0B, ')'},
  /* Some characters after numerical keys */
  {0x0C, '_'}, {0x0D, '+'}, {0x0E, '\b'}, {0x0F, '\t'},
  /* Alphabet! */
  {0x10, 'Q'}, {0x11, 'W'}, {0x12, 'E'}, {0x13, 'R'}, {0x14, 'T'}, {0x15, 'Y'}, {0x16, 'U'}, {0x17, 'I'}, {0x18, 'O'}, {0x19, 'P'}, {0x1A, '{'}, {0x1B, '}'}, {0x1C, 0x0D},
  {0x1E, 'A'}, {0x1F, 'S'}, {0x20, 'D'}, {0x21, 'F'}, {0x22, 'G'}, {0x23, 'H'}, {0x24, 'J'}, {0x25, 'K'}, {0x26, 'L'}, {0x27, ':'}, {0x28, '"'}, {0x29, '~'},
  {0x2B, '|'}, {0x2C, 'Z'}, {0x2D, 'X'}, {0x2E, 'C'}, {0x2F, 'V'}, {0x30, 'B'}, {0x31, 'N'}, {0x32, 'M'}, {0x33, '<'}, {0x34, '>'}, {0x35, '?'}, {0x37, '*'},
  {0x39, ' '}, {0x47, '7'}, {0x48, '8'}, {0x49, '9'}, {0x4A, '-'},
               {0x4B, '4'}, {0x4C, '5'}, {0x4D, '6'}, {0x4E, '+'},
               {0x4F, '1'}, {0x50, '2'}, {0x51, '3'},
               {0x52, '0'}, {0x53, '.'}, {0x00, '\0'}
};

typedef struct {
    unsigned int lshift : 1;
    unsigned int rshift : 1;
    unsigned int lalt : 1;
    unsigned int ralt : 1;
    unsigned int lctrl : 1;
    unsigned int rctrl : 1;
} kybd_modifier_key_states;
static kybd_modifier_key_states modifier_keys;
static int extended;
static int pause_bytes_left;
// C is held: its make repeats, and only the first one with Ctrl down is a Ctrl+C
static int c_down;

// Num Lock is on at boot, whatever the firmware left behind; init sets the LEDs to match.
static int numlock;
static int numlock_down;
// Caps Lock's state lives in classic_keyboard. Scroll Lock only has a state and its LED.
static int capslock_down;
static int scrolllock;
static int scrolllock_down;

// Keys that only exist with the E0 prefix. The keypad keys with the same second byte are separate keys.
typedef struct {
    uint8_t scancode;
    uint16_t key;
} kybd_extended_scancode;
static const kybd_extended_scancode extended_scancodes[] = {
  {0x1C, 0x0D}, {0x35, '/'},
  {0x48, RORTHOX_KEY_UP}, {0x50, RORTHOX_KEY_DOWN}, {0x4B, RORTHOX_KEY_LEFT}, {0x4D, RORTHOX_KEY_RIGHT},
  {0x47, RORTHOX_KEY_HOME}, {0x4F, RORTHOX_KEY_END}, {0x52, RORTHOX_KEY_INSERT}, {0x53, RORTHOX_KEY_DELETE},
  {0x49, RORTHOX_KEY_PAGE_UP}, {0x51, RORTHOX_KEY_PAGE_DOWN},
  {0x00, 0}
};

// The keypad digits and the decimal point with Num Lock off (no prefix). Keypad 5 (4C) gives nothing.
static const kybd_extended_scancode numlock_off_scancodes[] = {
    {0x47, RORTHOX_KEY_HOME}, {0x48, RORTHOX_KEY_UP}, {0x49, RORTHOX_KEY_PAGE_UP}, {0x4B, RORTHOX_KEY_LEFT}, {0x4D, RORTHOX_KEY_RIGHT}, {0x4F, RORTHOX_KEY_END}, {0x50, RORTHOX_KEY_DOWN}, {0x51, RORTHOX_KEY_PAGE_DOWN}, {0x52, RORTHOX_KEY_INSERT}, {0x53, RORTHOX_KEY_DELETE}, {0x00, 0}};

int classic_keyboard_init(void);
void classic_keyboard_handle_interrupt(struct interrupt_frame *frame);
void keyboard_toggle_capslock(void);

struct keyboard classic_keyboard = {
    .name = {"Classic"}, // Not supporting the mac one's
    .init = classic_keyboard_init,
};

// The LEDs follow the lock keys: command 0xED, then the LED byte. The keyboard answers each byte
// with ACK or RESEND, and the answers come in through IRQ1 like keys, so an update moves on in
// the IRQ callback. One update at a time; a lock key during an update only changes `wanted`, and
// the end of the update sends it. Everything here runs with IF=0 (IRQ1 callback, and init before
// the first iret), so nothing else touches this state halfway.
enum ps2_led_phase
{
    PS2_LED_IDLE,
    PS2_LED_WAIT_COMMAND_ACK, // 0xED is out
    PS2_LED_WAIT_DATA_ACK,    // the LED byte is out
};
static struct
{
    enum ps2_led_phase phase;
    uint8_t wanted;  // the lock states as LED bits
    uint8_t sent;    // the LED byte of the update in flight
    uint8_t resends; // RESENDs answered in this update
    // The keyboard may be out of step (an update restarted without an answer, or a byte that
    // couldn't be written): run one more full update when this one ends
    uint8_t resync;
    uint8_t command_acked; // the keyboard ACKed 0xED in this update: it may wait for the LED byte
    uint32_t tick; // when the last byte went out
} keyboard_leds;

// Writes a byte to the controller (0x64) or the keyboard (0x60) once the controller has taken the
// last one. A controller that never takes it gives -EIO after PS2_WRITE_POLLS status reads.
static int ps2_write(uint16_t port, uint8_t byte)
{
    for (int i = 0; i < PS2_WRITE_POLLS; i++)
    {
        if (!(insb(PS2_PORT) & PS2_STATUS_INPUT_FULL))
        {
            outb(port, byte);
            return 0;
        }
    }
    return -EIO;
}

static void led_send(uint8_t byte, enum ps2_led_phase phase)
{
    if (ps2_write(KEYBOARD_INPUT_PORT, byte) < 0)
    {
        // Give up until the next lock key. The keyboard may still wait for an LED byte.
        keyboard_leds.phase = PS2_LED_IDLE;
        keyboard_leds.resync = 1;
        return;
    }
    keyboard_leds.phase = phase;
    keyboard_leds.tick = pit_get_ticks();
}

static void led_start(void)
{
    keyboard_leds.resends = 0;
    keyboard_leds.command_acked = 0;
    led_send(PS2_KEYBOARD_SET_LEDS, PS2_LED_WAIT_COMMAND_ACK);
}

// The update ended with an ACK for the LED byte
static void led_finish(void)
{
    keyboard_leds.phase = PS2_LED_IDLE;
    if (keyboard_leds.resync || keyboard_leds.sent != keyboard_leds.wanted)
    {
        keyboard_leds.resync = 0;
        led_start();
    }
}

// After a lock key changed: start an update, unless one is in flight (its end sends the new state)
static void led_request(void)
{
    int caps = keyboard_get_capslock(&classic_keyboard) == KEYBOARD_CAPS_LOCK_ON;
    keyboard_leds.wanted = (scrolllock ? PS2_LED_SCROLL_LOCK : 0) | (numlock ? PS2_LED_NUM_LOCK : 0) |
                           (caps ? PS2_LED_CAPS_LOCK : 0);
    if (keyboard_leds.phase == PS2_LED_IDLE)
    {
        led_start();
    }
    else if (pit_get_ticks() - keyboard_leds.tick >= PS2_LED_TIMEOUT_TICKS)
    {
        // No answer: start again. A real keyboard still waiting for the LED byte takes the new
        // 0xED as a new command, but QEMU takes it as the LED byte and then sees our LED byte as
        // a command (ACK for 0, else RESEND), so run one more full update at the end.
        keyboard_leds.resync = 1;
        led_start();
    }
}

// ACK or RESEND from the keyboard. With nothing in flight it is a late answer and is dropped.
static void led_answer(uint8_t answer)
{
    if (keyboard_leds.phase == PS2_LED_IDLE)
    {
        return;
    }
    if (answer == PS2_KEYBOARD_ACK)
    {
        if (keyboard_leds.phase == PS2_LED_WAIT_COMMAND_ACK)
        {
            keyboard_leds.command_acked = 1;
            keyboard_leds.sent = keyboard_leds.wanted;
            led_send(keyboard_leds.sent, PS2_LED_WAIT_DATA_ACK);
        }
        else
        {
            led_finish();
        }
        return;
    }
    if (keyboard_leds.resends >= PS2_LED_RESENDS)
    {
        // Give up until the next lock key. After an ACK of 0xED the keyboard may still wait for
        // the LED byte, so the next update runs once more at its end.
        keyboard_leds.phase = PS2_LED_IDLE;
        if (keyboard_leds.command_acked)
        {
            keyboard_leds.resync = 1;
        }
        return;
    }
    // RESEND for either byte starts again at 0xED: for a bad LED byte the keyboard wants the
    // command and the byte again (IBM), and it also brings QEMU back in step after a restart.
    keyboard_leds.resends++;
    led_send(PS2_KEYBOARD_SET_LEDS, PS2_LED_WAIT_COMMAND_ACK);
}

int classic_keyboard_init(void)
{
    idt_register_interrupt_callback(ISR_KEYBOARD_INTERRUPT, classic_keyboard_handle_interrupt);

    keyboard_set_capslock(&classic_keyboard, KEYBOARD_CAPS_LOCK_OFF);
    modifier_keys.lshift = 0;
    modifier_keys.rshift = 0;
    modifier_keys.lalt = 0;
    modifier_keys.ralt = 0;
    modifier_keys.lctrl = 0;
    modifier_keys.rctrl = 0;
    extended = 0;
    pause_bytes_left = 0;
    c_down = 0;
    numlock = 1;
    numlock_down = 0;
    capslock_down = 0;
    scrolllock = 0;
    scrolllock_down = 0;
    keyboard_leds.phase = PS2_LED_IDLE;
    keyboard_leds.resync = 0;

    // Enable the first PS/2 port (keyboard). If the controller never takes the command, carry on:
    // the keyboard may already be enabled.
    ps2_write(PS2_PORT, PS2_COMMAND_ENABLE_FIRST_PORT);
    // Num Lock on. The ACK waits in the controller until IF=1 after the first iret.
    led_request();
    return 0;
}

static uint8_t classic_keyboard_scancode_to_char(uint8_t scancode)
{
    int shift = modifier_keys.lshift || modifier_keys.rshift;
    int caps = keyboard_get_capslock(&classic_keyboard) == KEYBOARD_CAPS_LOCK_ON;
    const kybd_scancode *table = shift ? shift_modified_scancodes :
                                       (caps ? uppercase_scancodes : regular_scancodes);
    for (int i = 0; table[i].scancode != 0; i++)
    {
        if (table[i].scancode == scancode)
        {
            uint8_t c = table[i].chr;
            if (shift && caps && c >= 'A' && c <= 'Z')
            {
                c += 'a' - 'A';
            }
            return c;
        }
    }
    return 0;
}

// The key for a make code in a table of uint16_t keys, 0 when the table doesn't have it
static uint16_t classic_keyboard_find_key(const kybd_extended_scancode *table, uint8_t scancode)
{
    for (int i = 0; table[i].scancode != 0; i++)
    {
        if (table[i].scancode == scancode)
        {
            return table[i].key;
        }
    }
    return 0;
}

// Keypad 7 8 9 4 5 6 1 2 3 0 . (without the prefix): these follow Num Lock
static int classic_keyboard_is_keypad_digit(uint8_t scancode)
{
    return scancode >= 0x47 && scancode <= 0x53 && scancode != 0x4A && scancode != 0x4E;
}

static int classic_keyboard_ctrl_down(void)
{
    return modifier_keys.lctrl || modifier_keys.rctrl;
}

// Ctrl+C (the first make of C with Ctrl down): the keyboard owner of the console on the screen
// ends (process_kill), unless it leads the console: a shell gets the control code instead. With
// no owner nothing happens.
static void classic_keyboard_ctrl_c(void)
{
    struct process *owner = process_current();
    if (!owner)
    {
        return;
    }
    if (owner->console_leader)
    {
        keyboard_push(CLASSIC_KEYBOARD_CTRL_C_CODE);
        return;
    }
    process_kill(owner, KILL_FROM_KEYBOARD);
}

// A make with Ctrl down. Letters give their control code 1-26 (Ctrl+A to Ctrl+Z), found by
// scancode, so Shift and Caps Lock don't matter; Ctrl+C may end a program instead (repeat: C was
// already down). Every other key gives nothing.
static void classic_keyboard_handle_ctrl(uint8_t scancode, int repeat)
{
    if (scancode == CLASSIC_KEYBOARD_C)
    {
        if (!repeat)
        {
            classic_keyboard_ctrl_c();
        }
        return;
    }
    uint8_t c = 0;
    for (int i = 0; regular_scancodes[i].scancode != 0; i++)
    {
        if (regular_scancodes[i].scancode == scancode)
        {
            c = regular_scancodes[i].chr;
            break;
        }
    }
    if (c >= 'a' && c <= 'z')
    {
        keyboard_push(c - 'a' + 1);
    }
}

// The byte after E0. Only right Alt (E0 38, E0 B8) and right Ctrl (E0 1D, E0 9D) reach the
// modifier keys, so fake shifts change no state, and only makes of the keys in extended_scancodes
// give a key, none with Ctrl down. QEMU sends fake Alt releases and presses around Alt+Print
// Screen (B8 38, E0 B8 E0 38): each side's state still ends where the real keys left it.
static void classic_keyboard_handle_extended(uint8_t scancode)
{
    if (scancode == CLASSIC_KEYBOARD_ALT)
    {
        modifier_keys.ralt = 1;
        return;
    }
    if (scancode == CLASSIC_KEYBOARD_ALT_R)
    {
        modifier_keys.ralt = 0;
        return;
    }
    if (scancode == CLASSIC_KEYBOARD_CTRL)
    {
        modifier_keys.rctrl = 1;
        return;
    }
    if (scancode == CLASSIC_KEYBOARD_CTRL_R)
    {
        modifier_keys.rctrl = 0;
        return;
    }
    if ((scancode & CLASSIC_KEYBOARD_KEY_RELEASED) || classic_keyboard_ctrl_down())
    {
        return;
    }

    uint16_t key = classic_keyboard_find_key(extended_scancodes, scancode);
    if (key != 0)
    {
        keyboard_push(key);
    }
}

// IRQ1 callback. interrupt_handler owns the page directory, segments and EOI on both ends.
void classic_keyboard_handle_interrupt(struct interrupt_frame *frame)
{
    // One byte per interrupt: a second read here would take the next key's byte and lose it
    uint8_t scancode = insb(KEYBOARD_INPUT_PORT);

    // Answers to the LED command, in any state: never part of an E0 or E1 sequence, and in set 1
    // they would be breaks (of 7A and 7E), which give no key
    if (scancode == PS2_KEYBOARD_ACK || scancode == PS2_KEYBOARD_RESEND)
    {
        led_answer(scancode);
        return;
    }

    if (pause_bytes_left > 0)
    {
        pause_bytes_left--;
        return;
    }
    if (extended)
    {
        // Exactly one byte after E0, even if it is E0 or E1 itself
        extended = 0;
        classic_keyboard_handle_extended(scancode);
        return;
    }
    if (scancode == CLASSIC_KEYBOARD_EXTENDED)
    {
        extended = 1;
        return;
    }
    if (scancode == CLASSIC_KEYBOARD_PAUSE)
    {
        pause_bytes_left = CLASSIC_KEYBOARD_PAUSE_PAYLOAD;
        return;
    }

    // A held C repeats its make: c_repeat says this make is one of those
    int c_repeat = 0;
    switch (scancode)
    {
    case CLASSIC_KEYBOARD_NUMLOCK:
        // Held keys repeat their make code: toggle only on the first one
        if (!numlock_down)
        {
            numlock = !numlock;
            led_request();
        }
        numlock_down = 1;
        break;
    case CLASSIC_KEYBOARD_NUMLOCK_R:
        numlock_down = 0;
        break;
    case CLASSIC_KEYBOARD_CAPSLOCK:
        if (!capslock_down)
        {
            keyboard_toggle_capslock();
            led_request();
        }
        capslock_down = 1;
        break;
    case CLASSIC_KEYBOARD_CAPSLOCK_R:
        capslock_down = 0;
        break;
    case CLASSIC_KEYBOARD_SCROLLLOCK:
        if (!scrolllock_down)
        {
            scrolllock = !scrolllock;
            led_request();
        }
        scrolllock_down = 1;
        break;
    case CLASSIC_KEYBOARD_SCROLLLOCK_R:
        scrolllock_down = 0;
        break;
    case CLASSIC_KEYBOARD_LSHIFT:
        modifier_keys.lshift = 1;
        break;
    case CLASSIC_KEYBOARD_LSHIFT_R:
        modifier_keys.lshift = 0;
        break;
    case CLASSIC_KEYBOARD_RSHIFT:
        modifier_keys.rshift = 1;
        break;
    case CLASSIC_KEYBOARD_RSHIFT_R:
        modifier_keys.rshift = 0;
        break;
    case CLASSIC_KEYBOARD_ALT:
        modifier_keys.lalt = 1;
        break;
    case CLASSIC_KEYBOARD_ALT_R:
        modifier_keys.lalt = 0;
        break;
    case CLASSIC_KEYBOARD_CTRL:
        modifier_keys.lctrl = 1;
        break;
    case CLASSIC_KEYBOARD_CTRL_R:
        modifier_keys.lctrl = 0;
        break;
    case CLASSIC_KEYBOARD_C:
        c_repeat = c_down;
        c_down = 1;
        break;
    case CLASSIC_KEYBOARD_C_R:
        c_down = 0;
        break;
    default:
        break;
    }

    // Alt+F1 to Alt+F4 (either Alt, Ctrl may be down too) show console 1 to 4 and give no key. A
    // held F-key repeats its make: showing the console on the screen again does nothing.
    if ((modifier_keys.lalt || modifier_keys.ralt) && scancode >= CLASSIC_KEYBOARD_F1 &&
        scancode <= CLASSIC_KEYBOARD_F4)
    {
        console_show(scancode - CLASSIC_KEYBOARD_F1);
        return;
    }

    // With Ctrl down only letters give a key (breaks give none anyway)
    if (classic_keyboard_ctrl_down())
    {
        if (!(scancode & CLASSIC_KEYBOARD_KEY_RELEASED))
        {
            classic_keyboard_handle_ctrl(scancode, c_repeat);
        }
        return;
    }

    // With Num Lock off the keypad digits and the decimal point are navigation keys (breaks are
    // above 0x80, outside the keypad range)
    if (!numlock && classic_keyboard_is_keypad_digit(scancode))
    {
        uint16_t key = classic_keyboard_find_key(numlock_off_scancodes, scancode);
        if (key != 0)
        {
            keyboard_push(key);
        }
        return;
    }

    if (!(scancode & CLASSIC_KEYBOARD_KEY_RELEASED))
    {
        uint8_t c = classic_keyboard_scancode_to_char(scancode);
        if (c != 0) // valid scancode
        {
            keyboard_push(c);
        }
    }
}

void keyboard_toggle_capslock(void)
{
    KEYBOARD_CAPS_LOCK_STATE old_state = keyboard_get_capslock(&classic_keyboard);
    keyboard_set_capslock(&classic_keyboard, old_state == KEYBOARD_CAPS_LOCK_ON ? KEYBOARD_CAPS_LOCK_OFF : KEYBOARD_CAPS_LOCK_ON);
}

struct keyboard *classic_init(void)
{
    return &classic_keyboard; // the address
}
