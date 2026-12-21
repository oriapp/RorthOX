# Devices

How the drivers behave as seen from a program. The code is in `kernel/keyboard`, `kernel/time/rtc`,
`kernel/arch/x86/idt/pic.c` and `kernel/disk`.

## Keyboard

A PS/2 keyboard in scancode set 1 (`kernel/keyboard/classic.c`), one byte read per IRQ 1. Programs get keys with
syscall 2 (`getkey`): a byte 1-255 for a character, one of the `KEY_*` codes 0x100-0x109 for a navigation key
(`KEY_UP` 0x100, `KEY_DOWN`, `KEY_LEFT`, `KEY_RIGHT`, `KEY_HOME`, `KEY_END`, `KEY_INSERT`, `KEY_DELETE`, `KEY_PAGE_UP`,
`KEY_PAGE_DOWN` 0x109, in `config.mk`), or 0 when no key is waiting. Syscall 33 (`getkey_wait`) gives the same keys
but waits for one instead of returning 0. Only make codes give keys; releases give nothing.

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
- **Consoles:** Alt+F1 to Alt+F4 (left or right Alt, also with Ctrl held) show console 1 to 4 and give no key
  (see [consoles](processes.md#consoles)). Keys go only to the console on the screen. Showing the console that is
  already there does nothing, so a held F-key switches once. The other F-keys, and Alt with other keys, give what
  they gave before (nothing, or the plain key).
- **Ctrl:** with either Ctrl down a letter gives its control code, Ctrl+A 1 to Ctrl+Z 26, whatever Shift and Caps
  Lock say (so Ctrl+H, Ctrl+I and Ctrl+M give 8, 9 and 13, the codes of Backspace, Tab and Enter). Every other key,
  the E0 keys too, gives nothing with Ctrl down; the lock keys still toggle and Alt+F1 to Alt+F4 still switch.
  Ctrl+C gives no key: it ends the keyboard owner of the console on the screen, as `kill` does ([Ending a
  process](processes.md#ending-a-process)). A console's shell is never ended; it gets the code 3 instead, and its
  line reader drops the half-typed line. With no owner nothing happens. A held C ends at most one program: only
  its first make counts until it is released.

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
  after 3 RESENDs it gives up until the next lock key. If the keyboard ACKed 0xED in the update it gave up, it may
  still wait for the LED byte, so the next update is followed by one more full one.
- A keyboard that doesn't answer within 50 timer ticks (half a second) counts as stuck: the next lock key starts a
  new update. Because the keyboard may still be waiting for the LED byte then (QEMU would take the new 0xED as the
  LED byte), such an update is followed by one more full one. The same happens after a byte the controller never
  took.
- `rx-kbd` in gdb shows the lock states and the update in flight ([debugging](debugging.md)).

## CMOS clock

The battery-backed clock of the PC (MC146818A registers on ports 0x70 and 0x71, `kernel/time/rtc/rtc.c`). The
kernel prints it at boot (`System Time`, or `unavailable` when it can't be read), and programs get the date and time
with syscall 32 (`rorthox_get_time`, [the syscall reference](syscalls.md)) as a `struct rorthox_time`
(`include/rorthox/time.h`): year, month, day, hour, minute, second. It is the clock's own time, with no time zone.
The filesystem reads it too, once for each file or directory it creates, truncates or writes, to stamp the entry
([filesystem.md](filesystem.md)).

- **Reading:** the clock updates once a second, and its time bytes are undefined while it does. The reader waits until
  status A bit 7 (update in progress) is clear, which promises no update for the next 244 microseconds, reads the
  seconds, minutes, hours, day, month, year and status B, then waits and reads them all again. Only two reads that
  agree count, so a time is never pieced together from both sides of an update (23:59:59 on one side, the next day on
  the other). It tries 5 times and gives up with `-EIO`; each wait gives up after 100,000 reads of status A.
- **Formats:** BCD or binary (status B bit 2), 24-hour or 12-hour (status B bit 1; PM in bit 7 of the hour, 12 AM is
  0 and 12 PM is 12). A BCD byte with a digit above 9, a value out of range (seconds or minutes above 59, hour above
  23, day 0 or above 31, month 0 or above 12), PM in 24-hour mode and hour 0 in 12-hour mode give `-EIO`.
- **Lost power:** status D bit 7 clear means the clock lost its power and holds garbage; the reader gives `-EIO`.
- On any error nothing is written to the program's buffer. The syscall checks the whole buffer before it reads the
  clock (`-EFAULT` for one the program can't write).
- QEMU starts the clock at the host's time in UTC, or at `-rtc base=<date>T<time>` (`clock=vm` makes it run with the guest).

## Interrupt lines

The two 8259A PICs are set up at boot (`kernel_boot_init` in `kernel/arch/i686/kernel.asm`) for vectors 0x20-0x27
(master, IRQ 0-7) and 0x28-0x2F (slave, IRQ 8-15, on the master's IR2), edge triggered, with normal EOIs;
`kernel/arch/x86/idt/pic.c` sends the EOIs and keeps the counters. A line stays masked until it has a driver: the masks
set there unmask IRQ 0 (the timer), IRQ 1 (the keyboard) and IRQ 2 (the slave); the disk driver opens IRQ 14
right before the first program runs.

- **Counters:** every IRQ is counted per line, in a uint32_t that wraps, before the driver's handler runs.
  Programs read the counters with syscall 34 (`rorthox_irq_counts`, [the syscall reference](syscalls.md)): one
  per line, IRQ 0 first, up to `RORTHOX_IRQ_LINES` (16, `include/rorthox/irq.h`). `rx-irqs` in gdb and the
  `irqs:` line of the panic report ([debugging](debugging.md)) show them too.
- **Spurious IRQ 7 and 15:** a PIC that raised an interrupt but has no request left when the CPU takes it
  (noise, or a request that went away) answers with its IR7 vector. For IRQ 7 and 15 the kernel first reads
  that PIC's in-service register (OCW3 0x0B, then 0x0A to go back to the request register): with bit 7 clear
  the IRQ is spurious. A spurious IRQ 7 gets no EOI, a spurious IRQ 15 an EOI to the master only (the master
  did take the slave's request). Neither runs a handler or counts for its line: they have their own two
  counters, shown by `rx-irqs` and the panic report only (syscall 34 returns the 16 lines).
- **EOI:** the slave first, then the master, after the handler; the timer sends its own before it switches
  tasks.

## Disk

The primary master ATA drive, with PIO and 28-bit LBAs (`kernel/disk/disk.c`): READ SECTORS, WRITE SECTORS,
FLUSH CACHE and IDENTIFY DEVICE, one command at a time. How the filesystem uses it is in
[the filesystem notes](filesystem.md).

- **Waits:** every step waits for the status register: BSY and DRQ clear before a command (and DRDY for the
  ones that need it), DRQ for each sector, and at the end BSY clear with no ERR, DF or DRQ. ERR or DF anywhere
  give `-EIO`. The status register decides every wait; an interrupt only says "look again".
- **While the kernel boots** (the shell load) the waits poll: they read the status up to 1,000,000 times
  (100,000,000 for FLUSH CACHE) and give up with `-EIO`.
- **From the first program on** (`disk_enable_interrupts`, the last step of `kernel_main`): the drive's
  interrupts are switched on (Device Control 0x08) and IRQ 14 is unmasked. A wait for a sector or for the
  end of a write or flush blocks its task until IRQ 14 (or the next timer tick) before it reads the status at
  all, as the ATA host protocol does: a status read takes the drive's pending interrupt back. Each data
  sector is one such wait even when the drive is always ready first, so interrupts come in once per sector
  and no timer tick is lost to the sectors of a transfer. Other tasks run meanwhile, and when none can the
  CPU halts. IRQ 14 from a running program switches to the waiting task at once. When a timer tick came
  while the transferring task held the CPU (the CPU, not the drive, is the slow side: slow port accesses,
  real PIO), the task gives the others a turn once after that wait, so a long load doesn't keep the CPU
  from them. The drive raises IRQ 14 for each
  sector of a read, after each sector of a write but the first, and at the end of a flush. For the waits it
  raises nothing for (before a command, the first sector of a write, the end of a read), the driver reads the
  status 1,000 times before each block, so a drive that answers within about a millisecond doesn't cost a
  tick. A lost interrupt costs one tick per wait: if IRQ 14 never arrives, a 4 MiB load takes over a minute.
- **Deadlines:** 30 seconds for the waits before a command, the first one after it and a flush (a drive
  in standby may need that long to spin up), 10 seconds between sectors and at the end of a command. Then
  the call gives up with `-EIO`. The drive isn't reset and the command isn't retried.
- **Log:** each failed command writes one kernel log line from `ata`: a warning when a wait ran out, an
  error when the drive reported ERR or DF, with the command, LBA, sector count, status and error registers,
  the ticks and status reads the wait took, and the count so far. `rx-ata` in gdb shows whether the waits
  poll or block, the command in flight, the last status, IRQ 14's count and the failure counts, and `rx-locks`
  the task waiting for the disk ([debugging](debugging.md)).
- One command at a time: every caller holds the filesystem lock ([design](design.md#interrupts-and-locks)).
- In QEMU the polled reads at boot leave one IRQ 14 request waiting in the slave PIC. It is taken right after
  the shell starts, finds no wait and only reads the status.

## Known limitations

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
- A lost Ctrl break leaves Ctrl down: letters then give their control codes and every other key nothing, Enter
  and Backspace included, until Ctrl is pressed and released again.
- The CMOS clock was only read in QEMU, in BCD and 24-hour mode; binary and 12-hour clocks are covered by host checks.
- The century register isn't read: the clock gives years 2000-2099.
- The clock is read with interrupts off. A clock whose update flag stays set (broken hardware) costs 100,001 register
  reads, about 0.2 seconds on real hardware, before `-EIO`, and timer ticks are lost meanwhile; no read of the clock
  takes more than about 1,000,000. A program can repeat the call, so such a clock starves the other tasks while it
  runs. Only a hardware fault causes it: QEMU's clock never does.
- The spurious IRQ 7 and 15 check was only run against a model of the PICs (host check): QEMU makes a
  spurious IRQ only in rare races that no test can bring about.
- The interrupt counters are global: any program that may call syscall 34 sees how often every device
  interrupted, the keyboard's IRQ 1 included, and so can time another program's key presses (like Linux's
  `/proc/interrupts`). A program that pledges `klog` away gives up the call.
- A drive that stops answering holds the program that waits for it, and every other program's file call behind
  the filesystem lock, for up to 30 seconds per wait (10 between sectors) before the call gives up. The drive is
  not reset after a timeout, so on a real drive every later command waits again.
- The disk was only tried in QEMU, which answers the waits without an interrupt at once and never spins
  down. The interrupt points, the 1,000 status reads before a block and the deadlines follow the ATA
  standard but never met a real drive.
- The 1,000 status reads of a wait without an interrupt run with interrupts off. Where each port access
  is slow (nested virtualization) they can outlast a 10 ms tick, and that tick is lost.
- A transfer next to a program that only computes gets about half the CPU when the CPU is the slow side
  of the transfer, so such a load takes about twice as long as it does alone. The test boot word
  `ata_slow=` ([debugging](debugging.md)) makes every ATA pause slow to try this under QEMU.
