#ifndef _KERNEL_STACK_PROTECTOR_H
#define _KERNEL_STACK_PROTECTOR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The panic message of a stack protector hit. Defined only here.
#define STACK_SMASH_MESSAGE "stack smashing detected"

// The guard the compiler's canary checks compare with (-mstack-protector-guard=global). Its low
// byte is always 0 and it is never 0. Never log it or copy it to user space.
extern uintptr_t __stack_chk_guard;

// kernel.asm calls this once, right before kernel_main, while no C frame exists. Never call it
// from C: a protected caller would compare its canary with the new guard and panic.
void stack_guard_init(void);
// The compiler calls this when a canary changed. Panics; never returns.
void __stack_chk_fail(void) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

#endif // !_KERNEL_STACK_PROTECTOR_H
