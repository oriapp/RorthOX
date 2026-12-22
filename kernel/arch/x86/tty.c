#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

#include "config.h"
#include "include/kernel/kconfig.h"

#include "string/string.h"
#include "kernel.h"
#include "io/io.h"
#include "string/string.h"
#include "status.h"
#include "include/kernel/assert.h"

#include "include/kernel/tty.h"
#include "include/kernel/vga.h"
#include <asm/page.h>
#include "../../../../include/rorthox/console.h"

_Static_assert(VGA_WIDTH == RORTHOX_CONSOLE_COLUMNS, "tty width differs from the console programs see");
_Static_assert(VGA_HEIGHT == RORTHOX_CONSOLE_ROWS, "tty height differs from the console programs see");

#define VGA_CELLS (VGA_WIDTH * VGA_HEIGHT)
// The physical address of the VGA text page (colour text modes).
#define VGA_TEXT_PHYS 0xB8000

/*
 * A console: its own copy of the 80 x 25 text page (cells, character and colour like the VGA
 * page), where output goes on (row, col) and its colours. Every write goes to cells; the console
 * on the screen also writes the same cell to the VGA page (write-through), and every public write
 * call (print, printc, printf, terminal_writechar, terminal_backspace, terminal_move_cursor)
 * moves the CRT cursor once when it ends, not once per character. The page is never read back:
 * scrolling copies from cells (VRAM reads are slow on real VGA hardware). Alt+F1 to Alt+F4 put
 * another console on the screen (vt_show).
 *
 * Output goes to the console of the process whose task runs (each program writes to its own
 * console, on the screen or not), to the console on the screen when no process runs (boot), to
 * the console vt_write_to names while it runs, and to the console on the screen once a panic
 * started (terminal_panic). Console state changes only with IF=0 and nothing here blocks.
 */
struct vconsole
{
    uint16_t cells[VGA_CELLS];
    uint16_t row, col;
    uint8_t colour;     // attribute of cleared cells: white on the background
    uint8_t background; // background colour of every character written
};

int terminal_count = 0;
static volatile uint16_t *video_mem = 0;
static struct vconsole vconsoles[RORTHOX_CONSOLES];
// The console on the screen, 0 (console 1) at boot
static int vt_visible;
// Set by the first panic: from then on every write goes to the console on the screen
static int vt_panic;
// The console vt_write_to writes to while it runs, -1 otherwise
static int vt_forced = -1;

// The console of the process whose task runs, -1 when none runs (process.c)
int process_output_console(void);

void checkIndent(void);

int vt_visible_console(void)
{
    return vt_visible;
}

/// @brief The console that tty output goes to
static struct vconsole *vt_for_output(void)
{
    // After a panic: no task lookup, so a fault or a failed check on the way can't move it
    if (vt_panic)
    {
        return &vconsoles[vt_visible];
    }
    int console = vt_forced >= 0 ? vt_forced : process_output_console();
    if (console < 0 || console >= RORTHOX_CONSOLES)
    {
        console = vt_visible;
    }
    return &vconsoles[console];
}

/// @brief Stores one cell of a console, and on the VGA page when the console is on the screen
static void vt_set_cell(struct vconsole *vt, size_t index, uint16_t entry)
{
    vt->cells[index] = entry;
    if (vt == &vconsoles[vt_visible])
    {
        video_mem[index] = entry;
    }
}

/// @brief Moves the CRT cursor to the console's (col, row), only for the console on the screen
static void vt_cursor_sync(struct vconsole *vt)
{
    if (vt == &vconsoles[vt_visible])
    {
        update_cursor(vt->col, vt->row);
    }
}

int vt_show(int console)
{
    KASSERT(irqs_disabled());
    // The panic screen stays, and showing the console on the screen again (a held key repeats)
    // does nothing
    if (vt_panic || console < 0 || console >= RORTHOX_CONSOLES || console == vt_visible)
    {
        return 0;
    }
    vt_visible = console;
    struct vconsole *vt = &vconsoles[console];
    for (size_t i = 0; i < VGA_CELLS; i++)
    {
        video_mem[i] = vt->cells[i];
    }
    update_cursor(vt->col, vt->row);
    return 1;
}

void vt_write_to(int console, const char *str)
{
    int saved = vt_forced;
    vt_forced = console;
    print(str);
    vt_forced = saved;
}

/// @brief Puts a char into video memory
/// @param x pos
/// @param y pos
/// @param c character
/// @param colour VGA color
void terminal_putchar(int x, int y, char c, char colour)
{
    struct vconsole *vt = vt_for_output();

    // Only cells of the visible screen: anything else would land outside the text page
    if (x < 0 || x >= VGA_WIDTH || y < 0 || y >= VGA_HEIGHT)
    {
        return;
    }

    const size_t index = (y * VGA_WIDTH) + x;
    vt_set_cell(vt, index, vga_entry(c, vga_entry_color(colour, vt->background)));
}

/// @brief Moves back one cell (to the last column of the row above at column 0) and erases that
/// cell; the CRT cursor stays
static void vt_backspace(struct vconsole *vt)
{
    if (vt->row == 0 && vt->col == 0)
    {
        return;
    }

    if (vt->col == 0)
    {
        vt->row--;
        vt->col = VGA_WIDTH - 1;
    }
    else
    {
        vt->col--;
    }

    // Store the blank directly: writing it as a character would move the position on again
    terminal_putchar(vt->col, vt->row, ' ', vt->colour);
}

/// @brief Simulates delete key: moves back one cell (to the last column of the row above at
/// column 0) and erases that cell
void terminal_backspace(void)
{
    struct vconsole *vt = vt_for_output();
    vt_backspace(vt);
    vt_cursor_sync(vt);
}

/// @brief Moves the cursor by delta cells (negative = back), across rows, without touching the
/// screen. The new place must be on the visible page: nothing scrolls
/// @param delta cells to move
/// @return 0, or -EINVARG (cursor unchanged) if the new place would be off the page
int terminal_move_cursor(int delta)
{
    struct vconsole *vt = vt_for_output();
    const int last_cell = VGA_CELLS - 1;
    const int position = vt->row * VGA_WIDTH + vt->col;

    // Compare before adding: position is small, so neither side can overflow, even for INT_MIN or INT_MAX
    if (delta < -position || delta > last_cell - position)
    {
        return -EINVARG;
    }

    const int new_position = position + delta;
    vt->row = new_position / VGA_WIDTH;
    vt->col = new_position % VGA_WIDTH;
    vt_cursor_sync(vt);
    return 0;
}

/// @brief Writes one character ('\n' and '\b' interpreted) at the position and moves it on; the
/// CRT cursor stays (the public call that writes moves it once at its end)
static void vt_writechar(char c, char colour)
{
    struct vconsole *vt = vt_for_output();

    if (c == '\n')
    {
        vt->row++;
        vt->col = 0;
        checkIndent();
        return;
    }

    if (c == 0x08)
    {
        vt_backspace(vt);
        return;
    }

    terminal_putchar(vt->col, vt->row, c, colour);
    vt->col++;
    checkIndent();
}

/// @brief Formats given char and puts into screen, then moves the CRT cursor behind it
/// @param c
/// @param colour
void terminal_writechar(char c, char colour)
{
    vt_writechar(c, colour);
    vt_cursor_sync(vt_for_output());
}

// CRT controller (colour mode, Miscellaneous Output bit 0 set): index port, data port, and the
// cursor location registers (high and low byte of the cell number)
#define VGA_CTRL_PORT 0x3D4
#define VGA_DATA_PORT 0x3D5
#define VGA_CURSOR_HIGH 0x0E
#define VGA_CURSOR_LOW 0x0F

/// @brief Moves the CRT cursor to (x, y). Callers in this file go through vt_cursor_sync, which
/// does this only for the console on the screen
/// @param x pos
/// @param y pos
void update_cursor(uint8_t x, uint8_t y)
{
    const size_t pos = y * VGA_WIDTH + x;

    outb(VGA_CTRL_PORT, VGA_CURSOR_LOW);
    outb(VGA_DATA_PORT, (uint8_t)(pos & 0xFF));
    outb(VGA_CTRL_PORT, VGA_CURSOR_HIGH);
    outb(VGA_DATA_PORT, (uint8_t)((pos >> 8) & 0xFF));
}

/// @brief Initilize values and screen, also deletes BIOS info and etc
void terminal_background_color(vga_color_t colour);

/// @brief call on system panic, shutdown! The panic takes over the console on the screen: from
/// here on all output goes there, whatever runs
/// @param bg_colour
void terminal_panic(vga_color_t bg_colour)
{
    if (vt_visible < 0 || vt_visible >= RORTHOX_CONSOLES)
    {
        vt_visible = 0;
    }
    vt_panic = 1;
    terminal_initialize(bg_colour);
}

/// @brief Clears a console to bg_colour with the copyright line on top
static void vt_reset(struct vconsole *vt, vga_color_t bg_colour)
{
    size_t x, y;
    vt->row = 0;
    vt->col = 0;
    vt->background = bg_colour;
    vt->colour = vga_entry_color(15, vt->background);

    for (y = 0; y < VGA_HEIGHT; y++)
    {
        for (x = 0; x < VGA_WIDTH; x++)
        {
            const size_t index = y * VGA_WIDTH + x; // x and y cordinate to into index
            vt_set_cell(vt, index, vga_entry(0x00, vt->colour));

            char copyright[] = "Copyright (C) R C N, GPL-2.0";
            if ((x < sizeof(copyright) / sizeof(char)) && y == 0)
            {
                vt_set_cell(vt, index, vga_entry(copyright[x], vt->colour));
                vt->col++;
            }
            else if ((x <= sizeof(copyright) / sizeof(char)) && y == 0)
            {
                vt->col = 0;
                vt->row++;
            }
        }
    }
}

/// @brief Clears every console (the console on the screen alone after a panic)
void terminal_initialize(vga_color_t bg_colour)
{
    // Clear the BIOS stuff
    video_mem = phys_to_virt(VGA_TEXT_PHYS);
    if (vt_panic)
    {
        vt_reset(&vconsoles[vt_visible], bg_colour);
    }
    else
    {
        for (int i = 0; i < RORTHOX_CONSOLES; i++)
        {
            vt_reset(&vconsoles[i], bg_colour);
        }
    }

    terminal_count++; // 0 = First init
}

/// @brief Writes a string without moving the CRT cursor
static void vt_print(const char *str, char colour)
{
    size_t len = strlen(str);
    size_t i;
    for (i = 0; i < len; i++)
    {
        vt_writechar(str[i], colour);
    }
}

/// @brief prints a string to the screen
/// @param str string
void print(const char *str)
{
    vt_print(str, 15);
    vt_cursor_sync(vt_for_output());
}

/// @brief prints in a specific color
/// @param str
/// @param color
void printc(const char *str, unsigned int color)
{
    vt_print(str, color);
    vt_cursor_sync(vt_for_output());
}

/// @brief Moves every row of a console up by one, clears the last row and puts the cursor row
/// on it. The cells move in the console's copy; the console on the screen then gets its whole
/// page from that copy (the VGA page is never read)
static void terminal_scroll(struct vconsole *vt)
{
    size_t i;

    // Whole 16-bit cells, so every character keeps its colour
    for (i = 0; i < (VGA_HEIGHT - 1) * VGA_WIDTH; i++)
    {
        vt->cells[i] = vt->cells[i + VGA_WIDTH];
    }
    for (; i < VGA_CELLS; i++)
    {
        vt->cells[i] = vga_entry(' ', vt->colour);
    }
    if (vt == &vconsoles[vt_visible])
    {
        for (i = 0; i < VGA_CELLS; i++)
        {
            video_mem[i] = vt->cells[i];
        }
    }
    vt->row = VGA_HEIGHT - 1;
}

/// @brief call when using video memory directly, avoid overflowing a row or the screen
void checkIndent(void)
{
    struct vconsole *vt = vt_for_output();

    if (vt->col >= VGA_WIDTH)
    {
        vt->col = 0;
        vt->row++;
    }

    if (vt->row >= VGA_HEIGHT)
    {
        terminal_scroll(vt);
    }
}

int vprintf(const char *format, va_list args);

int printf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int count = vprintf(format, args);
    va_end(args);
    return count;
}

static void print_bool(int b)
{
    if (b)
    {
        vt_print("True", 15);
    }
    else
    {
        vt_print("False", 15);
    }
}

static void print_bin(unsigned int x)
{
    vt_print("0b", 15);
    char buf[33];
    buf[32] = '\0';
    for (int i = 31; i >= 0; i--)
    {
        buf[i] = (x & 1) + '0';
        x >>= 1;
    }
    vt_print(buf, 15);
}

static void vt_print_hex(unsigned int x)
{
    vt_print("0x", 15);
    char buf[9];
    buf[8] = '\0';
    int i = 0;
    for (i = 7; i >= 0; i--)
    {
        buf[i] = "0123456789ABCDEF"[x & 0xF];
        x >>= 4;
    }
    vt_print(buf, 15);
}

void print_hex(unsigned int x)
{
    vt_print_hex(x);
    vt_cursor_sync(vt_for_output());
}

int vprintf(const char *format, va_list args)
{
    struct vconsole *vt = vt_for_output();
    int count = 0;
    for (const char *p = format; *p; p++)
    {
        int trailing_percent = (*p == '%' && !p[1]);
        if (*p != '%' || trailing_percent)
        {
            if (*p == '\n')
            {
                vt->row++;
                vt->col = 0;
                checkIndent();
            }
            else
            {
                terminal_putchar(vt->col, vt->row, *p, 15);
                vt->col++;
                checkIndent();
                count++;
            }
            if (trailing_percent)
                break;
            continue;
        }

        switch (*++p)
        {
        case 'i': // Integer to ASCII
            int ival = va_arg(args, int);
            vt_print(itoa(ival), 15);
            count += strlen(itoa(ival));
            break;

        case 's': // String
            char *sval = va_arg(args, char *);
            vt_print(sval, 15);
            count += strlen(sval);
            break;
        case 'b': // Boolean value
            int bval = va_arg(args, int);
            print_bool(bval);
            count += strlen(bval ? "true" : "false");
            break;
        case 'x': // Hexadecimal value
            unsigned int xval = va_arg(args, unsigned int);
            vt_print_hex(xval);
            count += 10;
            break;
        case 'B': // Binary value
            unsigned int bival = va_arg(args, unsigned int);
            print_bin(bival);
            count += 32;
            break;
        default:
            terminal_putchar(vt->col, vt->row, *p, 15);
            vt->col++;
            checkIndent();
            count++;
            break;
        }
    }
    vt_cursor_sync(vt);
    return count;
}

/*
 * Debug I/O (dbg_putc, dbg_puts and dbg_puts_printable are in console.c)
 */

// QEMU's isa-debug-exit device ends QEMU with status (code << 1) | 1. Without the device the
// write goes nowhere and the caller carries on.
void dbg_exit(uint8_t code)
{
    if (IS_ENABLED(CONFIG_TEST_HOOKS) && RORTHOX_DEBUG_EXIT_PORT)
    {
        outb(RORTHOX_DEBUG_EXIT_PORT, code);
    }
}
