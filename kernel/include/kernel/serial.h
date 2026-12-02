#ifndef _KERNEL_SERIAL_H
#define _KERNEL_SERIAL_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Sets up the 16550 UART at RORTHOX_SERIAL_PORT for 115200 baud 8N1 with polled output, and
// adds it to the consoles if it echoes a byte in loopback mode. Without CONFIG_SERIAL or a UART
// it does nothing more. Call once with IF=0, after idt_init.
void serial_init(void);
// Sends len bytes, each '\n' as "\r\n". Does nothing without a UART. Never waits forever: when
// the transmitter doesn't empty in time the rest of the write is dropped, and later writes are
// dropped until it is empty again.
void serial_write(const char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_SERIAL_H
