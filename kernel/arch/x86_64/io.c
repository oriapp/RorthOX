#include "io/io.h"

// Port I/O for the PC devices in kernel/arch/x86 (the i686 kernel has them in io/io.asm).

unsigned char insb(unsigned short port)
{
    unsigned char value;
    asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

unsigned short insw(unsigned short port)
{
    unsigned short value;
    asm volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

void outb(unsigned short port, unsigned char val)
{
    asm volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

void outw(unsigned short port, unsigned short val)
{
    asm volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}

void insw_string(unsigned short port, void *buf, unsigned int words)
{
    unsigned long count = words;
    asm volatile("cld; rep insw" : "+D"(buf), "+c"(count) : "d"(port) : "memory");
}

void outsw_string(unsigned short port, const void *buf, unsigned int words)
{
    unsigned long count = words;
    asm volatile("cld; rep outsw" : "+S"(buf), "+c"(count) : "d"(port) : "memory");
}
