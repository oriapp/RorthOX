#ifndef _KERNEL_TTY_H
#define _KERNEL_TTY_H

#include <stddef.h>
#include <stdint.h>
#include "vga.h"


#ifdef __cplusplus
extern "C" {
#endif


void terminal_putchar(int x, int y, char c, char colour);
void terminal_backspace(void);
int terminal_move_cursor(int delta);
void terminal_writechar(char c, char colour);
void update_cursor(uint8_t x, uint8_t y);
void terminal_panic(vga_color_t bg_colour);
void terminal_initialize(vga_color_t bg_colour);
void print(const char* str);
void print_hex(unsigned int x);
int printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
void printc(const char* str, unsigned int color);

/*
* Debug I/O: dbg_putc, dbg_puts and dbg_puts_printable write to every console (console.c)
*/
void dbg_putc(char c);
void dbg_puts(const char *str);
void dbg_puts_printable(const char *str);
void dbg_exit(uint8_t code);

#ifdef __cplusplus
}
#endif

#endif
