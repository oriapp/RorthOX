# Devices

How the drivers behave as seen from a program. The code is in `kernel/keyboard`.

## Keyboard

A PS/2 keyboard in scancode set 1 (`kernel/keyboard/classic.c`), one byte read per IRQ 1. Programs get keys with
syscall 2 (`getkey`): a byte 1-255 for a character, one of the `KEY_*` codes 0x100-0x109 for a navigation key
(`KEY_UP` 0x100, `KEY_DOWN`, `KEY_LEFT`, `KEY_RIGHT`, `KEY_HOME`, `KEY_END`, `KEY_INSERT`, `KEY_DELETE`, `KEY_PAGE_UP`,
`KEY_PAGE_DOWN` 0x109, in `config.mk`), or 0 when no key is waiting. Only make codes give keys; releases give nothing.

- **Shift and Caps Lock:** either Shift gives the symbols (`!@#...`) and upper case. Caps Lock gives upper case
  letters only, and Shift with Caps Lock on gives lower case letters.
- **Lock keys:** Caps Lock, Num Lock and Scroll Lock each toggle once per press. A held key repeats its make code,
  and only the first one counts, until the key is released. Num Lock starts on and Caps Lock and Scroll Lock start
  off, whatever the BIOS or GRUB left behind. Scroll Lock only changes its state and its LED; nothing else uses it yet.
- **The keypad, Num Lock on:** digits and `.`.
- **The keypad, Num Lock off:** the keys act as the navigation keys printed on them:

  | Key | Make code | Gives |
  |---|---|---|
  | 7 | 0x47 | `KEY_HOME` |
  | 8 | 0x48 | `KEY_UP` |
  | 9 | 0x49 | `KEY_PAGE_UP` |
  | 4 | 0x4B | `KEY_LEFT` |
  | 5 | 0x4C | nothing |
  | 6 | 0x4D | `KEY_RIGHT` |
  | 1 | 0x4F | `KEY_END` |
  | 2 | 0x50 | `KEY_DOWN` |
  | 3 | 0x51 | `KEY_PAGE_DOWN` |
  | 0 | 0x52 | `KEY_INSERT` |
  | . | 0x53 | `KEY_DELETE` |

  These keys used to give nothing with Num Lock off; syscall 2 now returns the `KEY_*` codes above for them. Its
  interface is unchanged.
- **Both Num Lock states:** keypad `-` (0x4A), `+` (0x4E), `*` (0x37), `/` (E0 35) and Enter (E0 1C) always type
  their character. Shift changes nothing on the keypad.
- **The separate navigation keys** (arrows, Home, End, Insert, Delete, Page Up, Page Down, all with the E0 prefix)
  give their `KEY_*` code whatever the Num Lock state. Print Screen, the fake shifts some keyboards send around them,
  and Pause give nothing.

### LEDs

The keyboard LEDs show the three lock states. At boot the driver sets them to Num Lock on, and after every toggle
it sends the keyboard command 0xED and then the LED byte (bit 0 Scroll Lock, bit 1 Num Lock, bit 2 Caps Lock). The
keyboard answers each byte with ACK (0xFA) or RESEND (0xFE); the answers come in on IRQ 1 like keys, and the driver
takes them before any key decoding, so they never become keys and never break an E0 or E1 sequence, also when they
come late. Before each byte it waits for the controller to take the last one (status port 0x64, bit 1 clear), for at
most 100,000 status reads.

- One update at a time. A lock key pressed during an update only changes what is wanted; when the keyboard ACKs
  the LED byte and the lock states have changed since, the driver sends them once more.
- RESEND for either byte starts the update again at 0xED, as the keyboard's specification asks for the LED byte;
  after 3 RESENDs it gives up until the next lock key.
- A keyboard that doesn't answer within 50 timer ticks (half a second) counts as stuck: the next lock key starts a
  new update. Because the keyboard may still be waiting for the LED byte then (QEMU would take the new 0xED as the
  LED byte), such an update is followed by one more full one. The same happens after a byte the controller never
  took.
- `rx-kbd` in gdb shows the lock states and the update in flight ([debugging](debugging.md)).

### Known limitations

- The LEDs were only tried in QEMU, whose keyboard answers at once and keeps sending keys while it waits for the LED
  byte. With such a keyboard, if it stops answering, the LEDs can lag behind the lock states until a lock key is
  pressed half a second or more later.
- A real IBM-style keyboard stops scanning after 0xED until it gets the LED byte. If an update is cut off there (a
  lost ACK of 0xED, an LED byte the controller never took, or three RESENDs of the LED byte), the keyboard sends no
  more keys, so no lock key can start a new update, and it stays silent until a reboot. Restarting a stuck update
  from the timer instead of from the next lock key is future work.
- The per-process key queue holds 1024 unread keys; more are dropped.
- The driver drops the two bytes after each E1 (Pause), so a cut-off Pause sequence swallows up to two real key bytes.
- Caps, Num and Scroll Lock each toggle on the first make and re-arm on their break, so a lost break makes the next press of that key count for nothing.
