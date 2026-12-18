#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <stdint.h>

#define KEYBOARD_CAPS_LOCK_ON 1
#define KEYBOARD_CAPS_LOCK_OFF 0

#ifdef __cplusplus
extern "C" {
#endif

typedef int KEYBOARD_CAPS_LOCK_STATE;

struct process;

typedef int (*KEYBOARD_INIT_FUNCTION)(void);


struct keyboard
{
    KEYBOARD_INIT_FUNCTION init;
    char name[20];

    KEYBOARD_CAPS_LOCK_STATE capslock_state;

    struct keyboard *next;
};

int keyboard_init(void);
int keyboard_insert(struct keyboard *keyboard);
void keyboard_set_capslock(struct keyboard *keyboard, KEYBOARD_CAPS_LOCK_STATE state);
KEYBOARD_CAPS_LOCK_STATE keyboard_get_capslock(struct keyboard *keyboard);
// A key is a byte (1-255) or one of the RORTHOX_KEY_* values. 0 means no key.
// Queues the key for the keyboard owner (process_current) and wakes it if it waits for one. IRQ1.
void keyboard_push(uint16_t key);
// The next key of the current task's process, or of process; 0 when its queue is empty.
uint16_t keyboard_pop(void);
uint16_t keyboard_pop_process(struct process *process);
// If process's task waits for a key (syscall 33) and its queue has one, makes that key the
// task's syscall result and the task runnable. IF=0.
void keyboard_wake_waiter(struct process *process);

#ifdef __cplusplus
}
#endif

#endif // !KEYBOARD_H