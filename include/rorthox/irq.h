#ifndef RORTHOX_IRQ_H
#define RORTHOX_IRQ_H

// The interrupt lines of the two 8259A PICs (master IRQ 0-7, slave IRQ 8-15). Syscall 34
// (irq_counts) returns this number and writes at most this many counters, one uint32_t per line
// in line order, each counting the interrupts of that line since boot and wrapping modulo 2^32.
#define RORTHOX_IRQ_LINES 16

#endif
