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

void kernel_main();
void print(const char* str);
// void terminal_writechar(char c, char colour);
void panic(const char *msg) __attribute__((noreturn));
void kernel_page();
void kernel_registers();

#ifdef __cplusplus
}
#endif

#endif // !KERNEL_H