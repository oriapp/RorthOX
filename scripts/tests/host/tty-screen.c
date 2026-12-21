/*
 * Host check for scripts/tests/tty-backspace.sh and scripts/tests/tty-scroll.sh: the real
 * kernel/arch/i686/tty.c, built with the host C compiler, writing to a VGA text page mapped at
 * its real address 0xB8000 (one 4 KiB page; the pages below and above are not mapped, so a store
 * outside the page stops the case with SIGSEGV). The 96 bytes after the 80 x 25 screen
 * (0xB8FA0-0xB8FFF) are filled with a pattern that must stay. outb() is a stub that keeps the
 * cursor position written to the CRT controller (0x3D4/0x3D5).
 *
 * Every case runs in its own process, starts from terminal_initialize() with every screen cell
 * set to a known character/colour, and compares all cells, the row, the column and the cursor
 * with a small model of what the terminal must do.
 *
 * Group "backspace" (K24): backspace at (0,0), in the middle of a row, at column 0 of a later row
 * (goes to column 79 of the row above), many times across rows, on the last row, through
 * terminal_backspace() and through print("\b"), and the next character lands on the erased cell.
 *
 * Group "scroll" (K7): the screen is 80 x 25; print, printc, terminal_writechar and printf
 * (literal text, newlines, %i, an unknown format character) scroll at the bottom instead of
 * writing below row 24; scrolled rows keep both bytes of every cell and the new bottom row is
 * cleared to spaces in the terminal colour; terminal_putchar ignores coordinates off the screen;
 * a long mixed run of output never leaves the screen page.
 *
 * Group "cursor": terminal_move_cursor() within a row, across rows, to the first and last cell,
 * one past them, INT_MIN/INT_MAX and other off-page deltas, and on a scrolled screen. A move
 * changes no cell; a valid one sets row, column and the CRT cursor, a refused one (-EINVARG)
 * changes none of them; the next output lands at the new place.
 *
 * Group "consoles" (9J2): terminal_initialize clears all four consoles; output to a hidden
 * console stays in its cells (VGA page and CRT cursor untouched), also when it scrolls; vt_show
 * copies a console's page and cursor exactly, and showing the console on the screen again or one
 * that doesn't exist does nothing; output goes to the running process's console (a stub of
 * process_output_console), else to the one on the screen; vt_write_to writes to the console it
 * names; a panic takes the console on the screen, keeps all later output there and stops switches.
 *
 * Group "cursor-sync": each public write call (print, printc, printf, terminal_writechar,
 * terminal_backspace, terminal_move_cursor, vt_write_to) moves the CRT cursor once, at its end,
 * also across a wrap and a scroll; output to a hidden console moves it never.
 *
 * Group "cells": every case of the groups above again, and after every tty call (print,
 * printc, printf, terminal_writechar, terminal_putchar, terminal_backspace, terminal_move_cursor,
 * vt_show, vt_write_to, terminal_panic) the cells of the console on the screen must equal the
 * VGA page (write-through).
 *
 * Usage: tty-screen backspace|scroll|cursor|consoles|cursor-sync|cells
 * Prints "tty-screen <group> host check: <failed> of <cases> cases failed".
 */
#include <stdint.h>
#include <stdarg.h>

// tty.c has its own printf and vprintf: rename them so the check can use the host printf.
#define printf kernel_printf
#define vprintf kernel_vprintf
#include "arch/i686/tty.c"
#undef printf
#undef vprintf

#include "host.h"

// The consoles of tty.c: console 1 (index 0) is on the screen in every group but "consoles"
#define TTY (&vconsoles[0])
#define VISIBLE (&vconsoles[vt_visible])

// The console of the running process (process.c in the kernel): none (-1) but in group
// "consoles", where a case sets it
static int running_console = -1;
int process_output_console(void)
{
    return running_console;
}

// vt_show asserts that interrupts are off (the keyboard interrupt is its only caller). The checks
// run "with interrupts off"; the case vt_show_needs_irqs_off turns them on and expects the PANIC,
// which comes back to the case instead of stopping the host process.
static int irqs_off = 1;
static void *panic_jump[5];
static int panicked;
int irqs_disabled(void)
{
    return irqs_off;
}
void PANIC(const char *msg, const char *file, int line)
{
    panicked = 1;
    __builtin_longjmp(panic_jump, 1);
}

void *mmap(void *addr, unsigned long length, int prot, int flags, int fd, long offset);
int munmap(void *addr, unsigned long length);
int strcmp(const char *a, const char *b);

#define VGA_ADDRESS 0xB8000UL
#define PAGE 4096UL
#define COLS 80
#define CELLS (COLS * 25)
#define SCREEN_BYTES (CELLS * 2)
#define GUARD 0xCC
#define WHITE 0x0F
#define CLEAR (0x20 | (WHITE << 8))

static volatile uint16_t *const vga = (volatile uint16_t *)VGA_ADDRESS;
static volatile uint8_t *const vga_bytes = (volatile uint8_t *)VGA_ADDRESS;

// The CRT controller: the register selected through 0x3D4 and the cursor location it holds, and
// how many times the location was written (the high byte, which update_cursor writes last).
static int crtc_index;
static int cursor_reg = -1;
static int cursor_writes;

void outb(unsigned short port, unsigned char val)
{
    if (port == 0x3D4)
    {
        crtc_index = val;
    }
    else if (port == 0x3D5)
    {
        if (cursor_reg < 0)
        {
            cursor_reg = 0;
        }
        if (crtc_index == 0x0F)
        {
            cursor_reg = (cursor_reg & 0xFF00) | val;
        }
        else if (crtc_index == 0x0E)
        {
            cursor_reg = (cursor_reg & 0x00FF) | (val << 8);
            cursor_writes++;
        }
    }
}

unsigned char insb(unsigned short port)
{
    return 0;
}

// The model: what the screen, row and column must be.
static uint16_t want[CELLS];
static int want_row, want_col, height;

static void model_scroll(void)
{
    for (int i = 0; i < CELLS - COLS; i++)
    {
        want[i] = want[i + COLS];
    }
    for (int i = CELLS - COLS; i < CELLS; i++)
    {
        want[i] = CLEAR;
    }
    want_row = 24;
}

static void model_newline(void)
{
    want_col = 0;
    want_row++;
    if (want_row >= 25)
    {
        model_scroll();
    }
}

static void model_put(char c, int attr)
{
    want[want_row * COLS + want_col] = (uint8_t)c | (attr << 8);
    want_col++;
    if (want_col >= COLS)
    {
        model_newline();
    }
}

static void model_backspace(void)
{
    if (want_row == 0 && want_col == 0)
    {
        return;
    }
    if (want_col == 0)
    {
        want_row--;
        want_col = COLS - 1;
    }
    else
    {
        want_col--;
    }
    want[want_row * COLS + want_col] = ' ' | (WHITE << 8);
}

// Text through print(): '\n' and '\b' are interpreted, everything else is a white character.
static void model_print(const char *s, int attr)
{
    for (; *s; s++)
    {
        if (*s == '\n')
        {
            model_newline();
        }
        else if (*s == 0x08)
        {
            model_backspace();
        }
        else
        {
            model_put(*s, attr);
        }
    }
}

static void set_position(int col, int row)
{
    TTY->col = col;
    TTY->row = row;
    want_col = col;
    want_row = row;
}

static void cells_check(const char *call);

// A fresh terminal: terminal_initialize(black), then every cell a known character and colour,
// the bytes after the screen a guard pattern, and the model in the same state.
static void setup(void)
{
    terminal_initialize(VGA_COLOR_BLACK);
    cells_check("terminal_initialize");
    for (int i = 0; i < CELLS; i++)
    {
        uint16_t v = (uint16_t)('a' + i % 26) | (uint16_t)((0x10 + i % 7) << 8);
        vga[i] = v;
        TTY->cells[i] = v;
        want[i] = v;
    }
    for (unsigned long i = SCREEN_BYTES; i < PAGE; i++)
    {
        vga_bytes[i] = GUARD;
    }
    set_position(TTY->col, TTY->row);
    cursor_reg = -1;
    cursor_writes = 0;
}

static int problems;

#define BAD(...) do { if (problems++ < 8) { printf("  FAIL " __VA_ARGS__); printf("\n"); } } while (0)

// Group "cells": after every tty call of a case, the cells of the console on the screen must
// equal the VGA page.
static int check_cells;
static int tty_calls;

static void cells_check(const char *call)
{
    tty_calls++;
    if (!check_cells)
    {
        return;
    }
    for (int i = 0; i < CELLS; i++)
    {
        if (VISIBLE->cells[i] != vga[i])
        {
            BAD("after call %d (%s): cell (%d,%d) of console %d holds %c/0x%02x, the VGA page %c/0x%02x", tty_calls,
                call, i % COLS, i / COLS, vt_visible, VISIBLE->cells[i] & 0xFF, VISIBLE->cells[i] >> 8, vga[i] & 0xFF,
                vga[i] >> 8);
            break;
        }
    }
}

static int cells_check_int(int result, const char *call)
{
    cells_check(call);
    return result;
}

// Every tty call of the cases below goes through cells_check (the macros only apply from here on,
// so tty.c itself is unchanged).
#define print(s) (print(s), cells_check("print"))
#define printc(s, c) (printc(s, c), cells_check("printc"))
#define terminal_writechar(c, a) (terminal_writechar(c, a), cells_check("terminal_writechar"))
#define terminal_putchar(x, y, c, a) (terminal_putchar(x, y, c, a), cells_check("terminal_putchar"))
#define terminal_backspace() (terminal_backspace(), cells_check("terminal_backspace"))
#define terminal_move_cursor(d) cells_check_int(terminal_move_cursor(d), "terminal_move_cursor")
#define kernel_printf(...) cells_check_int(kernel_printf(__VA_ARGS__), "printf")
#define vt_show(n) cells_check_int(vt_show(n), "vt_show")
#define vt_write_to(n, s) (vt_write_to(n, s), cells_check("vt_write_to"))
#define terminal_panic(c) (terminal_panic(c), cells_check("terminal_panic"))

// Compare everything with the model. cursor: also check the CRT cursor.
static void verify(const char *what, int cursor)
{
    for (int i = 0; i < CELLS; i++)
    {
        if (vga[i] != want[i])
        {
            BAD("%s: cell (%d,%d) is %c/0x%02x, expected %c/0x%02x", what, i % COLS, i / COLS,
                vga[i] & 0xFF, vga[i] >> 8, want[i] & 0xFF, want[i] >> 8);
            break;
        }
    }
    for (unsigned long i = SCREEN_BYTES; i < PAGE; i++)
    {
        if (vga_bytes[i] != GUARD)
        {
            BAD("%s: byte 0x%lx after the screen was written", what, VGA_ADDRESS + i);
            break;
        }
    }
    if (TTY->col != want_col || TTY->row != want_row)
    {
        BAD("%s: position (%d,%d), expected (%d,%d)", what, TTY->col, TTY->row, want_col, want_row);
    }
    if (cursor && cursor_reg != want_row * COLS + want_col)
    {
        BAD("%s: VGA cursor at %d, expected %d (%d,%d)", what, cursor_reg, want_row * COLS + want_col,
            want_col, want_row);
    }
}

// --- group backspace (K24) ---

static void bs_origin(void)
{
    setup();
    set_position(0, 0);
    terminal_writechar(0x08, WHITE);
    verify("backspace at (0,0)", 0);
}

static void bs_middle(void)
{
    setup();
    set_position(10, 3);
    terminal_writechar(0x08, WHITE);
    model_backspace();
    verify("backspace at (10,3)", 1);
    terminal_writechar('Y', 0x0E);
    model_put('Y', 0x0E);
    verify("character after backspace at (10,3)", 1);
}

static void bs_row_start(void)
{
    setup();
    set_position(0, 1);
    terminal_writechar(0x08, WHITE);
    model_backspace();
    verify("backspace at (0,1)", 1);
}

static void bs_row_start_then_char(void)
{
    setup();
    set_position(0, 2);
    terminal_writechar(0x08, WHITE);
    model_backspace();
    verify("backspace at (0,2)", 1);
    terminal_writechar('X', 0x0E);
    model_put('X', 0x0E);
    verify("character after backspace at (0,2)", 1);
}

static void bs_direct(void)
{
    setup();
    set_position(0, 6);
    terminal_backspace();
    model_backspace();
    verify("terminal_backspace() at (0,6)", 1);
}

static void bs_print(void)
{
    // The syscall path: one print() with a full row, a backspace and a replacement.
    setup();
    set_position(0, 7);
    char line[COLS + 3];
    for (int i = 0; i < COLS; i++)
    {
        line[i] = i == COLS - 1 ? 'Z' : '0' + i % 10;
    }
    line[COLS] = 0x08;
    line[COLS + 1] = 'R';
    line[COLS + 2] = 0;
    print(line);
    model_print(line, WHITE);
    verify("print(80 characters, backspace, R) from (0,7)", 1);
    if ((vga[7 * COLS + COLS - 1] & 0xFF) != 'R' || want_row != 8 || want_col != 0)
    {
        BAD("print(80 characters, backspace, R): R is not at (79,7)");
    }
}

static void bs_across_rows(void)
{
    setup();
    set_position(3, 5);
    for (int i = 0; i < 84; i++)
    {
        terminal_writechar(0x08, WHITE);
        model_backspace();
        verify("84 backspaces from (3,5)", 1);
        if (problems)
        {
            printf("  (after backspace %d)\n", i + 1);
            return;
        }
    }
    if (want_col != COLS - 1 || want_row != 3)
    {
        BAD("84 backspaces from (3,5) should end at (79,3)");
    }
}

static void bs_to_origin(void)
{
    setup();
    set_position(5, 2);
    for (int i = 0; i < 2 * COLS + 5 + 3; i++)
    {
        terminal_writechar(0x08, WHITE);
        model_backspace();
    }
    verify("backspaces from (5,2) past (0,0)", 1);
}

static void bs_last_row(void)
{
    setup();
    set_position(0, height - 1);
    terminal_writechar(0x08, WHITE);
    model_backspace();
    verify("backspace at column 0 of the last row", 1);
    set_position(5, height - 1);
    terminal_writechar(0x08, WHITE);
    model_backspace();
    verify("backspace at (5, last row)", 1);
    terminal_writechar('L', WHITE);
    model_put('L', WHITE);
    verify("character after backspace on the last row", 1);
}

// --- group scroll (K7) ---

static void sc_size(void)
{
    if (VGA_WIDTH != 80 || VGA_HEIGHT != 25)
    {
        BAD("the terminal is %d x %d, expected the full 80 x 25 text screen", VGA_WIDTH, VGA_HEIGHT);
    }
}

static int numbered(char *out, const char *what, int n, int len)
{
    int k = 0;
    for (const char *p = what; *p; p++)
    {
        out[k++] = *p;
    }
    out[k++] = '0' + n / 100 % 10;
    out[k++] = '0' + n / 10 % 10;
    out[k++] = '0' + n % 10;
    while (k < len)
    {
        out[k++] = 'a' + (n + k) % 26;
    }
    out[k] = 0;
    return k;
}

static void sc_print_lines(void)
{
    setup();
    char line[100];
    for (int n = 1; n <= 64; n++)
    {
        numbered(line, "line ", n, 10 + n % 50);
        line[10 + n % 50] = '\n';
        line[11 + n % 50] = 0;
        print(line);
        model_print(line, WHITE);
        verify("print, 64 lines", 1);
        if (problems)
        {
            printf("  (after line %d)\n", n);
            return;
        }
    }
    print("end");
    model_print("end", WHITE);
    verify("print, 64 lines and an end marker", 1);
    if (want_row != 24 || want_col != 3)
    {
        BAD("model: end marker not on row 24");
    }
}

static void sc_wrap(void)
{
    setup();
    char block[COLS + 1];
    for (int n = 1; n <= 40; n++)
    {
        numbered(block, "block ", n, COLS);
        print(block);
        model_print(block, WHITE);
        verify("print, 40 blocks of 80 characters", 1);
        if (problems)
        {
            printf("  (after block %d)\n", n);
            return;
        }
    }
}

static void sc_colours(void)
{
    // Both bytes of every cell move: each line has its own colour.
    setup();
    char line[100];
    for (int n = 1; n <= 40; n++)
    {
        numbered(line, "colour ", n, 20 + n);
        line[20 + n] = '\n';
        line[21 + n] = 0;
        printc(line, 1 + n % 15);
        model_print(line, 1 + n % 15);
        verify("printc, 40 lines in 15 colours", 1);
        if (problems)
        {
            printf("  (after line %d)\n", n);
            return;
        }
    }
}

static void sc_putchar(void)
{
    // The putchar syscall calls terminal_writechar for each character.
    setup();
    for (int i = 0; i < 30 * COLS + 7; i++)
    {
        char c = i % 97 == 96 ? '\n' : 'A' + i % 26;
        terminal_writechar(c, WHITE);
        if (c == '\n')
        {
            model_newline();
        }
        else
        {
            model_put(c, WHITE);
        }
        verify("terminal_writechar, 2407 characters", 1);
        if (problems)
        {
            printf("  (after character %d)\n", i + 1);
            return;
        }
    }
}

static void sc_printf(void)
{
    // Kernel printf writes literal text and newlines itself, %i through print. Its VGA cursor
    // stays on the last cell it wrote (unchanged by K7), so only cells and position are compared.
    setup();
    char text[100];
    for (int n = 1; n <= 40; n++)
    {
        int count = kernel_printf("printf line %i of 40 with some text\n", n);
        int k = 0;
        for (const char *p = "printf line "; *p; p++)
        {
            text[k++] = *p;
        }
        const char *digits = itoa(n);
        for (const char *p = digits; *p; p++)
        {
            text[k++] = *p;
        }
        for (const char *p = " of 40 with some text\n"; *p; p++)
        {
            text[k++] = *p;
        }
        text[k] = 0;
        model_print(text, WHITE);
        verify("printf with %i and newline, 40 lines", 0);
        if (count != k - 1)
        {
            BAD("printf line %d returned %d, expected %d", n, count, k - 1);
        }
        if (problems)
        {
            printf("  (after line %d)\n", n);
            return;
        }
    }
}

static void sc_printf_wrap(void)
{
    // Literal text without newlines and the unknown-format path ("%q" prints q) wrap and scroll too.
    setup();
    for (int n = 0; n < 30; n++)
    {
        kernel_printf("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcd%q%q");
        model_print("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdqq", WHITE);
        verify("printf, 30 rows of literal text and %q", 0);
        if (problems)
        {
            printf("  (after row %d)\n", n + 1);
            return;
        }
    }
    kernel_printf("%q");
    model_print("q", WHITE);
    verify("printf, 30 rows of literal text and %q", 0);
}

static void sc_putchar_bounds(void)
{
    // terminal_putchar must not touch memory for a position off the screen.
    static const int pos[][2] = { { 80, 0 }, { 0, 25 }, { 79, 25 }, { 80, 24 }, { 1000, 1000 }, { -1, 0 }, { 0, -1 }, { -80, 1 } };
    for (unsigned i = 0; i < sizeof(pos) / sizeof(pos[0]); i++)
    {
        setup();
        set_position(4, 4);
        terminal_putchar(pos[i][0], pos[i][1], '!', 0x4E);
        verify("terminal_putchar off the screen", 0);
        if (problems)
        {
            printf("  (position %d,%d)\n", pos[i][0], pos[i][1]);
            return;
        }
    }
}

static void sc_stress(void)
{
    // A long mixed run: every path, every line length, thousands of scrolls.
    setup();
    unsigned seed = 12345;
    char text[300];
    for (int op = 0; op < 4000; op++)
    {
        seed = seed * 1103515245 + 12345;
        int len = (seed >> 8) % 230;
        for (int i = 0; i < len; i++)
        {
            seed = seed * 1103515245 + 12345;
            text[i] = (seed >> 16) % 9 == 0 ? '\n' : ' ' + 1 + (seed >> 16) % 90;
            if (text[i] == '%')
            {
                text[i] = '+';
            }
        }
        text[len] = 0;
        int how = op % 4;
        if (how == 0)
        {
            print(text);
            model_print(text, WHITE);
        }
        else if (how == 1)
        {
            printc(text, 2 + op % 13);
            model_print(text, 2 + op % 13);
        }
        else if (how == 2)
        {
            kernel_printf(text);
            model_print(text, WHITE);
        }
        else
        {
            for (int i = 0; i < len; i++)
            {
                terminal_writechar(text[i], WHITE);
            }
            model_print(text, WHITE);
        }
        // Kernel printf leaves the VGA cursor on the last cell it wrote (as before), so the cursor
        // is only compared after the other paths when they printed something.
        verify("mixed output, 4000 calls", how != 2 && len > 0);
        if (problems)
        {
            printf("  (after call %d)\n", op + 1);
            return;
        }
    }
}

// --- group cursor: terminal_move_cursor (syscall 11) ---

// One move: the result, and on success the new row/column and CRT cursor; on failure nothing
// changed, not even the CRT cursor. No screen cell changes either way.
static void move(int delta, int want_result)
{
    int before_reg = cursor_reg;
    int result = terminal_move_cursor(delta);
    if (result != want_result)
    {
        BAD("move %d from (%d,%d) returned %d, expected %d", delta, want_col, want_row, result, want_result);
    }
    if (want_result == 0)
    {
        int to = want_row * COLS + want_col + delta;
        want_row = to / COLS;
        want_col = to % COLS;
        verify("cursor move", 1);
    }
    else
    {
        verify("refused cursor move", 0);
        if (cursor_reg != before_reg)
        {
            BAD("refused move %d changed the VGA cursor to %d", delta, cursor_reg);
        }
    }
}

static void cu_row(void)
{
    setup();
    set_position(10, 3);
    move(-4, 0);
    move(7, 0);
    move(0, 0);
    terminal_writechar('Q', 0x0E);
    model_put('Q', 0x0E);
    verify("character after moving within a row", 1);
}

static void cu_rows(void)
{
    setup();
    set_position(0, 5);
    move(-1, 0);    // column 79 of the row above
    move(1, 0);
    set_position(78, 6);
    move(3, 0);     // (1,7)
    move(-250, 0);
    move(333, 0);
    move(-COLS, 0);
    print("ab");
    model_print("ab", WHITE);
    verify("print after moving across rows", 1);
    terminal_backspace();
    model_backspace();
    verify("backspace after moving across rows", 1);
}

static void cu_edges(void)
{
    setup();
    set_position(0, 0);
    move(0, 0);
    move(-1, -EINVARG);
    move(CELLS - 1, 0);    // the last cell
    move(1, -EINVARG);
    move(0, 0);
    terminal_writechar('E', WHITE);   // the last cell, then the screen scrolls
    model_put('E', WHITE);
    verify("character in the last cell after a move", 1);
    move(-(CELLS - 1), -EINVARG);  // (0,24) after the scroll: only 1920 cells before it
    move(-(CELLS - COLS), 0);
}

static void cu_extremes(void)
{
    static const int bad[] = { -2147483647 - 1, 2147483647, -1001, 1000, -2000, 2000, CELLS, -CELLS,
                               0x40000000, -0x40000000 };
    setup();
    set_position(40, 12);    // cell 1000: 1000 cells before it, 999 after
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
        move(bad[i], -EINVARG);
    }
    move(-1000, 0);
    move(1999, 0);
    move(-1999, 0);
}

static void cu_after_scroll(void)
{
    setup();
    char line[40];
    for (int n = 1; n <= 30; n++)
    {
        numbered(line, "scrolled ", n, 30);
        line[30] = '\n';
        line[31] = 0;
        print(line);
        model_print(line, WHITE);
    }
    print("tail");
    model_print("tail", WHITE);
    verify("30 lines before the moves", 1);
    move(-3, 0);
    move(-COLS, 0);
    terminal_writechar('M', 0x0C);
    model_put('M', 0x0C);
    verify("character after moving on a scrolled screen", 1);
    move(COLS + 1, 0);
    print("XYZ\n");
    model_print("XYZ\n", WHITE);
    verify("print and scroll after a move", 1);
}

// --- group consoles: four consoles, one on the screen (9J2) ---

static uint16_t page_before[CELLS];

static void save_page(void)
{
    for (int i = 0; i < CELLS; i++)
    {
        page_before[i] = vga[i];
    }
}

// The VGA page is what save_page saw, and nothing after the page was written
static void page_unchanged(const char *what)
{
    for (int i = 0; i < CELLS; i++)
    {
        if (vga[i] != page_before[i])
        {
            BAD("%s: cell (%d,%d) of the VGA page changed to %c/0x%02x", what, i % COLS, i / COLS, vga[i] & 0xFF,
                vga[i] >> 8);
            return;
        }
    }
    for (unsigned long i = SCREEN_BYTES; i < PAGE; i++)
    {
        if (vga_bytes[i] != GUARD)
        {
            BAD("%s: byte 0x%lx after the screen was written", what, VGA_ADDRESS + i);
            return;
        }
    }
}

// The VGA page holds exactly console n's cells, and the CRT cursor is at its place
static void page_is(int n, const char *what)
{
    for (int i = 0; i < CELLS; i++)
    {
        if (vga[i] != vconsoles[n].cells[i])
        {
            BAD("%s: cell (%d,%d) is %c/0x%02x, console %d has %c/0x%02x", what, i % COLS, i / COLS, vga[i] & 0xFF,
                vga[i] >> 8, n + 1, vconsoles[n].cells[i] & 0xFF, vconsoles[n].cells[i] >> 8);
            return;
        }
    }
    if (cursor_reg != vconsoles[n].row * COLS + vconsoles[n].col)
    {
        BAD("%s: VGA cursor at %d, console %d's is at %d", what, cursor_reg, n + 1,
            vconsoles[n].row * COLS + vconsoles[n].col);
    }
}

// Console n holds text (white on black) at (col, row)
static void console_has(int n, int col, int row, const char *text, const char *what)
{
    for (int i = 0; text[i]; i++)
    {
        uint16_t cell = vconsoles[n].cells[row * COLS + col + i];
        if (cell != ((uint8_t)text[i] | (WHITE << 8)))
        {
            BAD("%s: console %d cell (%d,%d) is %c/0x%02x, expected %c", what, n + 1, col + i, row, cell & 0xFF,
                cell >> 8, text[i]);
            return;
        }
    }
}

// Console 1's page is what the model says (it was hidden for a while)
static void console1_page_is_model(const char *what)
{
    for (int i = 0; i < CELLS; i++)
    {
        if (vga[i] != want[i])
        {
            BAD("%s: cell (%d,%d) is %c/0x%02x, expected %c/0x%02x", what, i % COLS, i / COLS, vga[i] & 0xFF,
                vga[i] >> 8, want[i] & 0xFF, want[i] >> 8);
            return;
        }
    }
}

static void vt_initialize_all(void)
{
    setup();
    for (int n = 0; n < RORTHOX_CONSOLES; n++)
    {
        // Console 1's cells are the pattern setup() wrote; the others as terminal_initialize left them
        // (not the wording of the header on row 0: it holds something, and every console the same)
        if (n > 0)
        {
            if (vconsoles[n].cells[0] == (WHITE << 8))
            {
                BAD("terminal_initialize: console %d has no header on row 0", n + 1);
            }
            for (int i = 0; i < CELLS; i++)
            {
                if (i >= COLS && vconsoles[n].cells[i] != (WHITE << 8))
                {
                    BAD("terminal_initialize: console %d cell (%d,%d) is not blank", n + 1, i % COLS, i / COLS);
                    break;
                }
                if (vconsoles[n].cells[i] != vconsoles[1].cells[i])
                {
                    BAD("terminal_initialize: console %d differs from console 2 at cell (%d,%d)", n + 1, i % COLS,
                        i / COLS);
                    break;
                }
            }
        }
        if (vconsoles[n].row != 1 || vconsoles[n].col != 0)
        {
            BAD("terminal_initialize: console %d at (%d,%d), expected (0,1)", n + 1, vconsoles[n].col, vconsoles[n].row);
        }
    }
    if (vt_visible_console() != 0)
    {
        BAD("console %d is on the screen after terminal_initialize, expected 1", vt_visible_console() + 1);
    }
}

static void vt_hidden_write(void)
{
    setup();
    save_page();
    running_console = 1;
    print("hidden\nline");
    printc("two", WHITE);
    terminal_writechar('!', WHITE);
    terminal_backspace();
    kernel_printf("%i", 42);
    if (terminal_move_cursor(-2) != 0)
    {
        BAD("cursor move on a hidden console refused");
    }
    page_unchanged("output to a hidden console");
    if (cursor_reg != -1)
    {
        BAD("output to a hidden console moved the CRT cursor to %d", cursor_reg);
    }
    console_has(1, 0, 1, "hidden", "output to a hidden console");
    console_has(1, 0, 2, "linetwo42", "output to a hidden console");
    if (vconsoles[1].col != 7 || vconsoles[1].row != 2)
    {
        BAD("hidden console at (%d,%d), expected (7,2)", vconsoles[1].col, vconsoles[1].row);
    }
    // Console 1 didn't move
    if (TTY->col != want_col || TTY->row != want_row)
    {
        BAD("console 1 moved to (%d,%d)", TTY->col, TTY->row);
    }
}

static void vt_show_copies(void)
{
    setup();
    running_console = 2;
    printc("blue", 0x01);
    print("\nthird console");
    if (vt_show(2) != 1 || vt_visible_console() != 2)
    {
        BAD("vt_show(2) didn't put console 3 on the screen");
    }
    page_is(2, "console 3 shown");
    if ((vga[COLS] & 0xFF) != 'b' || (vga[COLS] >> 8) != 0x01)
    {
        BAD("console 3's coloured text is not on the screen");
    }
    save_page();
    cursor_reg = -1;
    if (vt_show(2) != 0)
    {
        BAD("showing the console on the screen again returned 1");
    }
    page_unchanged("console 3 shown again");
    if (cursor_reg != -1)
    {
        BAD("showing the console on the screen again wrote the CRT cursor");
    }
    // Out of range: nothing
    if (vt_show(-1) != 0 || vt_show(RORTHOX_CONSOLES) != 0 || vt_visible_console() != 2)
    {
        BAD("vt_show of a console that doesn't exist changed the screen");
    }
    page_unchanged("vt_show out of range");
    // Console 1's page comes back exactly, cursor too
    if (vt_show(0) != 1)
    {
        BAD("vt_show(0) returned 0");
    }
    page_is(0, "console 1 shown again");
    console1_page_is_model("console 1 shown again");
}

static void vt_output_follows_process(void)
{
    setup();
    vt_show(1);
    // Console 1 is hidden now: its output stays in its cells
    running_console = 0;
    save_page();
    cursor_reg = -1;
    print("one");
    model_print("one", WHITE);
    page_unchanged("output to console 1 while console 2 is shown");
    if (cursor_reg != -1)
    {
        BAD("output to hidden console 1 moved the CRT cursor");
    }
    // The shown console writes through, and moves the CRT cursor
    running_console = 1;
    print("two");
    console_has(1, 0, 1, "two", "output to the shown console");
    page_is(1, "output to the shown console");
    // No process: the console on the screen
    running_console = -1;
    print("boot");
    console_has(1, 3, 1, "boot", "output with no process");
    page_is(1, "output with no process");
    vt_show(0);
    console1_page_is_model("console 1 shown again");
    verify("console 1 shown again", 1);
}

static void vt_hidden_scroll(void)
{
    setup();
    save_page();
    running_console = 3;
    char line[40];
    for (int n = 1; n <= 30; n++)
    {
        numbered(line, "hidden ", n, 20);
        line[20] = '\n';
        line[21] = 0;
        print(line);
    }
    page_unchanged("30 lines on a hidden console");
    // The console started at row 1: after 30 lines line 30 is on row 23, line 7 on row 0
    numbered(line, "hidden ", 30, 20);
    line[20] = 0;
    console_has(3, 0, 23, line, "hidden console scrolled");
    numbered(line, "hidden ", 7, 20);
    line[20] = 0;
    console_has(3, 0, 0, line, "hidden console scrolled");
    if (vconsoles[3].row != 24 || vconsoles[3].col != 0)
    {
        BAD("hidden console at (%d,%d) after 30 lines, expected (0,24)", vconsoles[3].col, vconsoles[3].row);
    }
    vt_show(3);
    page_is(3, "scrolled console shown");
}

static void vt_write_to_console(void)
{
    setup();
    running_console = 0;
    save_page();
    vt_write_to(2, "ended\n");
    page_unchanged("vt_write_to a hidden console");
    console_has(2, 0, 1, "ended", "vt_write_to");
    // Output goes back to the running process's console
    print("x");
    model_print("x", WHITE);
    verify("print after vt_write_to", 1);
    // Out of range: the console on the screen
    vt_write_to(RORTHOX_CONSOLES, "y");
    model_print("y", WHITE);
    verify("vt_write_to a console that doesn't exist", 1);
}

static void vt_panic_takes_screen(void)
{
    setup();
    running_console = 1;
    print("before");
    vt_show(1);
    running_console = 2;
    terminal_panic(VGA_COLOR_RED);
    // The console on the screen was cleared in red, with the same header on row 0 as terminal_initialize
    // wrote on the consoles nobody touched (console 4)
    uint16_t red = (WHITE | (VGA_COLOR_RED << 4)) << 8;
    if (vga[COLS] != red || vga[CELLS - 1] != red)
    {
        BAD("panic screen: cells 0x%04x 0x%04x", vga[COLS], vga[CELLS - 1]);
    }
    for (int i = 0; i < COLS; i++)
    {
        if ((vga[i] & 0xFF) != (vconsoles[3].cells[i] & 0xFF) || (vga[i] >> 8) != (red >> 8))
        {
            BAD("panic screen: row 0 cell %d is 0x%04x, the header there is %c", i, vga[i], vconsoles[3].cells[i] & 0xFF);
            break;
        }
    }
    if ((vga[0] & 0xFF) == 0)
    {
        BAD("panic screen: no header on row 0");
    }
    // Every later write goes there, whatever process the kernel thinks runs
    print("panic text");
    kernel_printf("%i", 7);
    if ((vga[COLS] & 0xFF) != 'p' || (vga[COLS + 10] & 0xFF) != '7')
    {
        BAD("panic output did not reach the screen");
    }
    if ((vconsoles[2].cells[COLS] & 0xFF) == 'p')
    {
        BAD("panic output went to the running process's hidden console");
    }
    vt_write_to(3, "z");
    if ((vga[COLS + 11] & 0xFF) != 'z')
    {
        BAD("vt_write_to after a panic did not reach the screen");
    }
    // The panic screen stays: no console switch
    save_page();
    if (vt_show(0) != 0 || vt_visible_console() != 1)
    {
        BAD("Alt+F1 after a panic switched the console");
    }
    page_unchanged("Alt+F1 after a panic");
}

// vt_show with interrupts on is a kernel bug: it panics before it touches anything
static void vt_show_needs_irqs_off(void)
{
    setup();
    save_page();
    irqs_off = 0;
    if (__builtin_setjmp(panic_jump) == 0)
    {
        vt_show(2);
    }
    irqs_off = 1;
    if (!panicked)
    {
        BAD("vt_show with interrupts on did not panic");
    }
    if (vt_visible_console() != 0)
    {
        BAD("vt_show with interrupts on changed the console on the screen");
    }
    page_unchanged("vt_show with interrupts on");
}

// --- group cursor-sync: one CRT cursor update per public write call ---

static void synced_once(const char *what)
{
    if (cursor_writes != 1)
    {
        BAD("%s: %d cursor updates, expected 1", what, cursor_writes);
    }
    verify(what, 1);
    cursor_writes = 0;
}

static void cs_print(void)
{
    // From (60,23): 40 characters wrap onto row 24, the newline scrolls, 59 more
    setup();
    set_position(60, 23);
    char text[101];
    for (int i = 0; i < 100; i++)
    {
        text[i] = i == 40 ? '\n' : 'a' + i % 26;
    }
    text[100] = 0;
    print(text);
    model_print(text, WHITE);
    synced_once("print of 100 characters with a wrap and a scroll");
}

static void cs_each_call(void)
{
    setup();
    set_position(10, 5);
    printc("colour", 0x0E);
    model_print("colour", 0x0E);
    synced_once("printc");
    kernel_printf("%i %s%x\n", 42, "s", 0xAB);
    model_print("42 s0x000000AB\n", WHITE);
    synced_once("printf");
    terminal_backspace();
    model_backspace();
    synced_once("terminal_backspace");
    print("ab\b");
    model_print("ab\b", WHITE);
    synced_once("print with a backspace");
    terminal_writechar('W', WHITE);
    model_put('W', WHITE);
    synced_once("terminal_writechar");
    terminal_move_cursor(-3);
    int to = want_row * COLS + want_col - 3;
    want_row = to / COLS;
    want_col = to % COLS;
    synced_once("terminal_move_cursor");
    vt_write_to(0, "to");
    model_print("to", WHITE);
    synced_once("vt_write_to the console on the screen");
}

static void cs_hidden(void)
{
    setup();
    running_console = 1;
    print("a\nb");
    printc("c", WHITE);
    kernel_printf("%i", 1);
    terminal_writechar('d', WHITE);
    terminal_backspace();
    terminal_move_cursor(-1);
    running_console = -1;
    vt_write_to(2, "e");
    if (cursor_writes != 0)
    {
        BAD("output to hidden consoles made %d cursor updates", cursor_writes);
    }
}

struct test_case
{
    const char *group;
    const char *name;
    void (*run)(void);
};

static const struct test_case cases[] = {
    {"backspace", "backspace at (0,0) changes nothing", bs_origin},
    {"backspace", "backspace in the middle of a row", bs_middle},
    {"backspace", "backspace at column 0 goes to column 79 of the row above", bs_row_start},
    {"backspace", "the next character lands on the erased cell", bs_row_start_then_char},
    {"backspace", "terminal_backspace() at column 0", bs_direct},
    {"backspace", "print of 80 characters, backspace and a replacement", bs_print},
    {"backspace", "84 backspaces across two rows", bs_across_rows},
    {"backspace", "backspaces past (0,0) stop there", bs_to_origin},
    {"backspace", "backspace on the last row", bs_last_row},
    {"scroll", "the screen is 80 x 25", sc_size},
    {"scroll", "print of 64 lines scrolls", sc_print_lines},
    {"scroll", "80-character blocks wrap and scroll", sc_wrap},
    {"scroll", "printc colours move with the text", sc_colours},
    {"scroll", "terminal_writechar scrolls", sc_putchar},
    {"scroll", "printf literal text, newline and %i scroll", sc_printf},
    {"scroll", "printf literal text and unknown format wrap and scroll", sc_printf_wrap},
    {"scroll", "terminal_putchar ignores positions off the screen", sc_putchar_bounds},
    {"scroll", "4000 mixed output calls stay on the screen", sc_stress},
    {"cursor", "moves within a row, then a character lands there", cu_row},
    {"cursor", "moves across rows, then print and backspace", cu_rows},
    {"cursor", "first and last cell, one past each refused", cu_edges},
    {"cursor", "INT_MIN, INT_MAX and off-page moves change nothing", cu_extremes},
    {"cursor", "moves on a scrolled screen", cu_after_scroll},
    {"consoles", "terminal_initialize clears every console, console 1 on the screen", vt_initialize_all},
    {"consoles", "output to a hidden console leaves the VGA page and the CRT cursor alone", vt_hidden_write},
    {"consoles", "vt_show copies the page and cursor exactly; again or out of range does nothing", vt_show_copies},
    {"consoles", "output goes to the running process's console, else the one on the screen", vt_output_follows_process},
    {"consoles", "a hidden console scrolls in its own cells", vt_hidden_scroll},
    {"consoles", "vt_write_to writes to the named console whatever runs", vt_write_to_console},
    {"consoles", "a panic takes the console on the screen and keeps it", vt_panic_takes_screen},
    {"consoles", "vt_show asserts that interrupts are off", vt_show_needs_irqs_off},
    {"cursor-sync", "print with a wrap and a scroll moves the cursor once", cs_print},
    {"cursor-sync", "every public write call moves the cursor once", cs_each_call},
    {"cursor-sync", "output to hidden consoles moves the cursor never", cs_hidden},
};

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "backspace") != 0 && strcmp(argv[1], "scroll") != 0 &&
                      strcmp(argv[1], "cursor") != 0 && strcmp(argv[1], "cells") != 0 &&
                      strcmp(argv[1], "consoles") != 0 && strcmp(argv[1], "cursor-sync") != 0))
    {
        printf("usage: tty-screen backspace|scroll|cursor|consoles|cursor-sync|cells\n");
        return 2;
    }
    const char *group = argv[1];
    check_cells = strcmp(group, "cells") == 0;
    height = VGA_HEIGHT;
    if (height > 25)
    {
        printf("VGA_HEIGHT %d is more than the 25 rows of the screen\n", height);
        return 2;
    }

    // One page at 0xB8000, the pages next to it unmapped.
    unsigned long lo = VGA_ADDRESS - PAGE;
    void *m = mmap((void *)lo, 3 * PAGE, 3 /* PROT_READ | PROT_WRITE */,
                   0x22 | 0x100000 /* MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE */, -1, 0);
    if (m != (void *)lo)
    {
        printf("could not map the VGA page at 0x%lx\n", VGA_ADDRESS);
        return 2;
    }
    if (munmap((void *)lo, PAGE) != 0 || munmap((void *)(VGA_ADDRESS + PAGE), PAGE) != 0)
    {
        printf("could not unmap the guard pages\n");
        return 2;
    }

    int total = 0, failed = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        if (!check_cells && strcmp(cases[i].group, group) != 0)
        {
            continue;
        }
        total++;
        fflush(0);
        pid_t pid = fork();
        if (pid == 0)
        {
            problems = 0;
            cases[i].run();
            fflush(0);
            _exit(problems ? 1 : 0);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) != pid)
        {
            printf("  FAIL %s: could not run the case\n", cases[i].name);
            failed++;
            continue;
        }
        if (WIFSIGNALED(status))
        {
            printf("  FAIL %s: stopped by signal %d (a store outside the screen page)\n", cases[i].name,
                   WTERMSIG(status));
            failed++;
        }
        else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        {
            printf("  FAIL %s\n", cases[i].name);
            failed++;
        }
        else
        {
            printf("  ok   %s\n", cases[i].name);
        }
    }
    printf("tty-screen %s host check: %d of %d cases failed\n", group, failed, total);
    return failed ? 1 : 0;
}
