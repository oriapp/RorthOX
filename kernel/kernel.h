#ifndef KERNEL_H
#define KERNEL_H

#define VGA_WIDTH 80
#define VGA_HEIGHT 25

#define KERNEL_BACKGROUND_COLOR VGA_COLOR_BLACK // BLUE

#ifdef __cplusplus
extern "C" {
#endif



// Number of elements in an array (not a pointer).
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

void kernel_main(void);
// void terminal_writechar(char c, char colour);
void panic(const char *msg) __attribute__((noreturn));
void kernel_page(void);
// The kernel's page directory and identity tables, built once at boot; task directories share its tables.
struct paging_4gb_chunk;
const struct paging_4gb_chunk *kernel_paging_chunk(void);
void kernel_registers(void);

#ifdef __cplusplus
}
#endif

#endif // !KERNEL_H