#ifndef ARCH_ARCH_H
#define ARCH_ARCH_H

/*
 * What the portable kernel needs from the CPU it runs on. Code outside kernel/arch should reach the
 * CPU only through this header and <asm/...> (kernel/arch/<arch>/include/asm); kstack.c still reads ESP itself. Each architecture
 * implements every function here: out of line in kernel/arch/<arch>, or static inline in its
 * <asm/arch.h>, included at the end (a function declared ARCH_INLINE here and not defined there
 * is a compile error where it is used).
 *
 * Also part of it, declared elsewhere:
 * - include/kernel/sys.h: irqs_disabled, arch_cycles, IRQ_OFF, PAUSE (halt for good) and
 *   IRQ_ON_AND_PAUSE (the idle halt).
 * - isr80h/syscall.h: arch_syscall_args, arch_syscall_set_return, arch_task_set_return (the
 *   syscall register ABI).
 * - <asm/frame.h>: struct interrupt_frame (what an interrupt entry hands the C code) and struct
 *   registers (a task's user registers, inside struct task). Portable code reads a frame only
 *   through the accessors below.
 *
 * Unless a comment says otherwise, every function runs with IF=0 in the kernel, on the kernel
 * stack of the task the call is for (or the boot stack before the first task).
 */

#include <stdint.h>
#include "include/kernel/sys.h"
// The memory part ("Memory" below), first: other parts may use its types.
#include <asm/page.h>

#define ARCH_INLINE static inline __attribute__((always_inline))

struct task;
struct interrupt_frame;
struct memmap;

// Boot, once from kernel_main before anything can fault: the segment and interrupt descriptor
// tables (all gates, exceptions report through the panic screen from here on) and the
// structure the CPU takes the kernel stack from on an entry from ring 3.
void arch_cpu_init(void);
// Boot, once from kernel_main after the memory map is read: 1 when this architecture runs the rest
// of the boot, 0 when it stops there (an architecture still being brought up; it logs what it
// reached). kernel_main then halts for good.
int arch_boot_continue(void);
// Boot, once from kernel_main after kheap_init: the kernel's own page tables, on an architecture
// that builds them that early (x86-64: kernel window, direct map of map's usable RAM, W^X, guard
// pages, then SMEP/SMAP/UMIP where the CPU has them). i686 builds them later, with paging_new_4gb.
void arch_mm_init(const struct memmap *map);
// Boot, once from kernel_main after paging is on and before the first task: checks the CPU for
// the floating point and SIMD state the kernel switches, panics without it, turns it on and
// loads the clean state.
ARCH_INLINE void arch_fpu_init(void);

// The kernel data segments, first thing on an entry from ring 3, which may have left any
// selector loaded, even a null one (kernel_page, the exception path). Touches no memory.
ARCH_INLINE void arch_kernel_segments(void);
// The user data segments, last thing before a return to ring 3 (task_page).
ARCH_INLINE void arch_user_segments(void);

// 1 when the frame's interrupt came from ring 3 (user mode), 0 from the kernel. Call after
// arch_kernel_segments.
ARCH_INLINE int arch_frame_from_user(const struct interrupt_frame *frame);
// The interrupted instruction's address.
ARCH_INLINE uintptr_t arch_frame_ip(const struct interrupt_frame *frame);
// The exception's error code (0 for a vector without one).
ARCH_INLINE uint32_t arch_frame_error(const struct interrupt_frame *frame);

// A new task's first user registers: it starts in ring 3 at entry with its stack at stack.
// task_init, before the task is published.
ARCH_INLINE void arch_task_init_user(struct task *task, uintptr_t entry, uintptr_t stack);
// Saves the user registers of an entry from ring 3 into the task (the interrupt and syscall
// paths, task_current_save_state). The task resumes from them in arch_task_return.
ARCH_INLINE void arch_task_save(struct task *task, const struct interrupt_frame *frame);
// Leaves the kernel into ring 3 with the task's saved registers, interrupts on. Kernel CR3 is
// gone by then (task_switch loaded the task's). Does not return.
ARCH_INLINE __attribute__((noreturn)) void arch_task_return(struct task *task);
// The blocking half of task_block and task_yield: saves the callee-saved registers on this
// stack, the stack pointer at *save, then runs task_schedule. Returns when
// arch_task_kernel_resume loads that stack pointer again.
ARCH_INLINE void arch_task_block_switch(uint32_t *save);
// Loads a stack pointer arch_task_block_switch saved and returns from that call, as the task
// that blocked (task_resume, after task_switch). Whatever ran on this stack is dropped.
ARCH_INLINE __attribute__((noreturn)) void arch_task_kernel_resume(uint32_t esp);
// Moves to the stack that ends at stack_top and calls function there, which must not return
// (task_enter_user, for a killed task). Whatever ran on this stack is dropped.
ARCH_INLINE __attribute__((noreturn)) void arch_call_on_stack(uint32_t stack_top, void (*function)(void));
// The stack the next entry from ring 3 starts on: the top of the running task's slot
// (task_switch, before the task's directory is loaded).
ARCH_INLINE void arch_set_kernel_stack(uint32_t top);

// The task's floating point and SIMD state: save the CPU's into the task, load the task's into
// the CPU, fill the task's with the clean state. task_switch moves it only when the owner changes.
ARCH_INLINE void arch_fpu_save(struct task *task);
ARCH_INLINE void arch_fpu_restore(struct task *task);
ARCH_INLINE void arch_fpu_task_init(struct task *task);

// Parts of the panic report (kernel/panic.c, from PANIC only). frame is the fatal exception's,
// or NULL for a PANIC without one; panic_ebp is PANIC's frame pointer and panic_return the
// address panic_report returns to in PANIC.
// The registers: the frame's and the control registers (cr2 is the exception's, or read now).
void arch_panic_registers(const struct interrupt_frame *frame, uintptr_t cr2, uintptr_t panic_ebp);
// The backtrace: the faulting address (or PANIC's), then the kernel stack's frame chain.
void arch_backtrace(const struct interrupt_frame *frame, uintptr_t panic_ebp, uintptr_t panic_return);

// Test builds (CONFIG_TEST_HOOKS) only, from kernel_main after arch_mm_init: raises, in
// ring 0, the CPU fault a fault= boot argument names (BOOT_FAULT_*, boot/args.h). Returns when
// the architecture can't raise that one.
void arch_test_fault(int kind);

// Memory: <asm/page.h> defines these (included above, as their types come first). Any IF state,
// any stack.
//   uintptr_t virt_to_phys(const void *virt); void *phys_to_virt(uintptr_t phys);
//     The physical address of the memory at a kernel pointer, and the kernel pointer to a
//     physical address. A page the kernel allocates for a program is mapped at user address
//     virt_to_phys(ptr): portable code keeps the kernel pointer and the user address apart, as on
//     x86-64 they differ.
//   int arch_is_user_addr(user_addr_t addr);
//     1 when addr is below the top of the user part of the address space.
//   ARCH_PHYS_LIMIT: the end of the physical memory the heap may use.
//   KERNEL_STACK_VA(phys): the address the kernel uses for a kernel stack slot at phys.
// User address spaces (arch_vm_t): one per task, sharing the kernel's mappings. Change one only
// with IF=0, under kernel CR3, while it is not loaded (arch_vm_map_range refuses the loaded one).
// Every return to ring 3 loads the task's with arch_vm_switch; with no PCID and no global user
// pages that drops every old user translation, so a change needs no TLB flush of its own.
//   arch_vm_t *arch_vm_new(const arch_vm_t *kernel);
//     A new one from the kernel's (kernel_paging_chunk), NULL when the heap is full.
//   void arch_vm_free(arch_vm_t *vm);
//     Frees what arch_vm_new and the mappings allocated, never the kernel's part.
//   int arch_vm_map_range(arch_vm_t *vm, user_addr_t uaddr, uintptr_t phys, size_t count, int flags);
//     Maps count pages from user address uaddr to physical address phys (both page-aligned) with
//     flags (VM_USER, VM_WRITE, VM_EXEC; present is implied). All or nothing: 0, or -EINVARG
//     (bad arguments, a range that wraps) or -ENOMEM and no translation has changed. Without
//     VM_USER the pages are kernel-only (process_free revokes a program's access so).
//   int arch_vm_user_translate(arch_vm_t *vm, user_addr_t uaddr, int write, uintptr_t *phys);
//     The physical address behind uaddr in *phys when ring 3 may read it (write: and write it)
//     at every level of the tables; else -EINVARG and *phys unchanged. Checks the tables only,
//     not who owns the memory (process_user_span).
//   void arch_vm_switch(arch_vm_t *vm);
//     Loads vm (task_switch, task_page_task).

#include <asm/arch.h>

#endif // !ARCH_ARCH_H
