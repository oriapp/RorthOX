#ifndef CLASSIC_KEYBOARD_H
#define CLASSIC_KEYBOARD_H

#include <stdint.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t scancode;
    char chr; // Character it corresponds to.
} kybd_scancode;

// 8042 controller: 0x64 is the status register when read and takes controller commands when
// written; a byte written to 0x60 goes to the keyboard. Status bit 1 (input buffer full) set means
// the controller hasn't taken the last byte yet, and nothing may be written to either port.
#define PS2_PORT 0x64
#define PS2_STATUS_INPUT_FULL 0x02
#define PS2_COMMAND_ENABLE_FIRST_PORT 0xAE
// Status reads to wait for the input buffer before giving up on a byte
#define PS2_WRITE_POLLS 100000

// Keyboard command 0xED and its data byte: bit 0 Scroll Lock, bit 1 Num Lock, bit 2 Caps Lock.
// The keyboard answers every byte with ACK or RESEND (IBM PS/2 keyboard technical reference).
#define PS2_KEYBOARD_SET_LEDS 0xED
#define PS2_KEYBOARD_ACK 0xFA
#define PS2_KEYBOARD_RESEND 0xFE
#define PS2_LED_SCROLL_LOCK 0x01
#define PS2_LED_NUM_LOCK 0x02
#define PS2_LED_CAPS_LOCK 0x04
// A keyboard answers within 20 ms; an update with no answer for this many PIT ticks is restarted
// by the next lock key
#define PS2_LED_TIMEOUT_TICKS 50
// RESENDs answered in one update before it gives up
#define PS2_LED_RESENDS 3

#define CLASSIC_KEYBOARD_KEY_RELEASED 0x80
#define ISR_KEYBOARD_INTERRUPT (RORTHOX_PIC_MASTER_VECTOR_BASE + 1)
#define KEYBOARD_INPUT_PORT 0x60

struct keyboard *classic_init(void);

#ifdef __cplusplus
}
#endif

#endif // !CLASSIC_KEYBOARD_H