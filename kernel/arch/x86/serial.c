#include <stdint.h>
#include "include/kernel/serial.h"
#include "include/kernel/console.h"
#include "include/kernel/assert.h"
#include "include/kernel/kconfig.h"
#include "config.h"
#include "io/io.h"

// 16550 registers, as offsets from RORTHOX_SERIAL_PORT (PC16550D data sheet, register map).
// With LCR.DLAB set, offsets 0 and 1 are the divisor latch (DLL, DLM) instead.
#define UART_DATA 0 // THR on write, RBR on read; DLL with DLAB
#define UART_IER 1  // DLM with DLAB
#define UART_FCR 2  // write; IIR on read
#define UART_IIR 2
#define UART_LCR 3
#define UART_MCR 4
#define UART_LSR 5

#define UART_LCR_DLAB 0x80
#define UART_LCR_8N1 0x03          // 8 data bits, no parity, 1 stop bit
#define UART_FCR_ENABLE_CLEAR 0xC7 // FIFOs on, clear RX and TX, RX trigger at 14 bytes
#define UART_IIR_FIFOS 0xC0        // both set: the FIFOs are on (16550A); 16450 and 8250 have none
#define UART_MCR_LOOPBACK 0x1E     // LOOP | OUT2 | OUT1 | RTS: TX is fed back to RX, the line stays idle
#define UART_MCR_NORMAL 0x03       // DTR | RTS, loopback off; OUT2 stays off (no IRQ4, output is polled)
#define UART_LSR_DR 0x01           // a received byte is waiting
#define UART_LSR_THRE 0x20         // THR empty; with the FIFOs on: the whole TX FIFO is empty

// Divisor 1: 1.8432 MHz / (16 * 1) = 115200 baud.
#define UART_DIVISOR 1
#define UART_FIFO_SIZE 16
// Not 0x00 or 0xFF: a port without a device reads 0xFF.
#define UART_PROBE_BYTE 0xAE
// LSR reads before giving up. One byte takes about 87 us at 115200 baud and a 16-byte FIFO about
// 1.4 ms; an ISA port read takes about 1 us, so 10000 reads leave room on real hardware.
#define UART_SPIN_LIMIT 10000

_Static_assert(RORTHOX_SERIAL_PORT > 0 && RORTHOX_SERIAL_PORT <= 0xFFFF - 7, "SERIAL_PORT must be the first of 8 I/O ports");

static int serial_present;
// The transmitter didn't empty in time. Each later write looks at LSR once and drops its bytes
// until THRE is back, so a stuck line costs one port read per write instead of a spin per byte.
static int serial_stalled;
// Bytes the transmitter takes after THRE was seen: the FIFO size, or 1 without FIFOs.
static unsigned int serial_burst;
// Bytes that still fit before LSR must be read again.
static unsigned int serial_room;

static const struct console serial_console = {
    .name = "serial",
    .write = serial_write,
};

static int serial_wait(uint8_t lsr_bit)
{
    for (int i = 0; i < UART_SPIN_LIMIT; i++)
    {
        if (insb(RORTHOX_SERIAL_PORT + UART_LSR) & lsr_bit)
        {
            return 1;
        }
    }
    return 0;
}

void serial_init(void)
{
    if (!IS_ENABLED(CONFIG_SERIAL))
    {
        return;
    }
    outb(RORTHOX_SERIAL_PORT + UART_LCR, 0x00); // DLAB off, so the next write reaches IER
    outb(RORTHOX_SERIAL_PORT + UART_IER, 0x00); // no UART interrupts (IRQ4 is masked in the PIC too)
    outb(RORTHOX_SERIAL_PORT + UART_LCR, UART_LCR_DLAB);
    outb(RORTHOX_SERIAL_PORT + UART_DATA, UART_DIVISOR & 0xFF);
    outb(RORTHOX_SERIAL_PORT + UART_IER, UART_DIVISOR >> 8);
    outb(RORTHOX_SERIAL_PORT + UART_LCR, UART_LCR_8N1);
    outb(RORTHOX_SERIAL_PORT + UART_FCR, UART_FCR_ENABLE_CLEAR);
    int fifos = (insb(RORTHOX_SERIAL_PORT + UART_IIR) & UART_IIR_FIFOS) == UART_IIR_FIFOS;

    for (int i = 0; i < UART_FIFO_SIZE && (insb(RORTHOX_SERIAL_PORT + UART_LSR) & UART_LSR_DR); i++)
    {
        insb(RORTHOX_SERIAL_PORT + UART_DATA); // drop a stale byte
    }
    // Loopback probe. A real 16550 needs one character time to move the byte, so wait for DR.
    // Without a UART the reads give 0xFF: DR looks set, but the byte doesn't match.
    outb(RORTHOX_SERIAL_PORT + UART_MCR, UART_MCR_LOOPBACK);
    outb(RORTHOX_SERIAL_PORT + UART_DATA, UART_PROBE_BYTE);
    if (!serial_wait(UART_LSR_DR) || insb(RORTHOX_SERIAL_PORT + UART_DATA) != UART_PROBE_BYTE)
    {
        return; // no UART: no console, nothing else is written to the port
    }
    outb(RORTHOX_SERIAL_PORT + UART_MCR, UART_MCR_NORMAL);

    serial_burst = fifos ? UART_FIFO_SIZE : 1;
    serial_room = 0;
    serial_present = 1;
    console_register(&serial_console);
}

static int serial_send(uint8_t c)
{
    if (serial_room == 0)
    {
        if (!serial_wait(UART_LSR_THRE))
        {
            serial_stalled = 1;
            return 0;
        }
        serial_room = serial_burst;
    }
    outb(RORTHOX_SERIAL_PORT + UART_DATA, c);
    serial_room--;
    return 1;
}

void serial_write(const char *buf, size_t len)
{
    if (!serial_present)
    {
        return;
    }
    // Polled output with IF=0: nothing can come in between the LSR read and the THR writes.
    KASSERT(irqs_disabled());
    if (serial_stalled)
    {
        if (!(insb(RORTHOX_SERIAL_PORT + UART_LSR) & UART_LSR_THRE))
        {
            return;
        }
        serial_stalled = 0;
        serial_room = serial_burst;
    }
    for (size_t i = 0; i < len; i++)
    {
        if (buf[i] == '\n' && !serial_send('\r'))
        {
            return;
        }
        if (!serial_send(buf[i]))
        {
            return;
        }
    }
}
