/*
 * Host check of the wait queues in kernel/task/task.c (scripts/tests/wait-queue.sh): the real
 * task.c on stubbed paging and heap code. Only the assembly is replaced: task_block_switch parks
 * the blocking task on a stack of its own (ucontext) and task_kernel_resume continues it, the way
 * task.asm leaves and re-enters task_block, so wait_queue_block really returns in the task that
 * blocked, after task_schedule and task_resume picked it.
 *
 * A test task blocks on a queue (with or without a deadline) and, once it resumes, records what
 * wait_queue_block returned and whether its syscall record survived, and parks again. The driver
 * calls wake_up_one, wake_up_all, task_wake_sleepers (a tick) and task_schedule, and after every
 * step compares the queues (head, tail, every wait_next, every task's waiting_on, state and saved
 * stack) with a model of FIFO queues, and each resume with the model's result.
 *
 *   fifo      tasks block in any order and wake_up_one gives them back in that order, a queue
 *             emptied and refilled keeps working, wake_up_one on an empty queue gives NULL
 *   all       wake_up_all wakes exactly the tasks on that queue, the count is right, and an
 *             empty queue gives 0
 *   deadline  a task whose deadline passes (also across the 2^32 wrap) leaves its queue (head,
 *             middle or tail) and resumes with WAIT_TIMED_OUT; a task without a deadline and a
 *             task not yet due stay; the others keep their order
 *   queues    two queues stay apart: waking or timing out on one leaves the other's tasks alone
 *   resume    a woken task resumes in the function that blocked, as the current task, with its
 *             syscall record, once the scheduler picks it; blocked tasks are never picked
 *   idle      all tasks blocked: the kernel halts (ticks) until a deadline passes, then resumes
 *             that task; a task woken meanwhile needs no halt
 *   random    1,200 seeded sequences of block, wake_up_one, wake_up_all, tick and schedule over
 *             5 tasks and 2 queues, every step checked against the model
 *   asserts   blocking with no current task, a task already on a queue, or one that is not
 *             runnable, freeing or discarding a blocked or woken-but-not-resumed task, entering
 *             ring 3 with a blocked task, and task_next with a blocked current task all PANIC
 * Each case runs in its own process. Prints "  <case>: <n> cases, <k> failed" for each.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

#include "kalloc.h"
#include "kernel.h"
#include "include/kernel/err.h"
#include "task/task.h"
#include "task/process.h"
#include "task/tss.h"
#include "isr80h/syscall.h"

extern struct task *current_task;
extern struct task *task_head;
extern struct task *task_tail;

// ---- stand-ins for what task.c calls outside its own file ----

const struct paging_4gb_chunk *kernel_paging_chunk(void)
{
    return 0;
}
struct paging_4gb_chunk *paging_new_directory(const struct paging_4gb_chunk *kernel)
{
    return kzalloc(sizeof(struct paging_4gb_chunk));
}
void paging_free_4gb(struct paging_4gb_chunk *chunk)
{
    kfree(chunk);
}
void paging_switch(struct paging_4gb_chunk *directory)
{
}
int paging_set(uint32_t *directory, void *virt, uint32_t val)
{
    return 0;
}
int paging_map(struct paging_4gb_chunk *directory, void *virt, void *phys, int flags)
{
    return 0;
}
uint32_t paging_get(uint32_t *directory, void *virt)
{
    return 0;
}
void *paging_get_physical_address(uint32_t *directory, void *virt)
{
    return virt;
}
int process_user_span(struct process *p, uint32_t a, int w, uint32_t *n)
{
    exit(4);
}
int paging_user_translate(uint32_t *d, uint32_t a, int w, void **p)
{
    exit(4);
}
static int kernel_pages;
void kernel_page()
{
    kernel_pages++;
}
void user_registers()
{
}
void fpu_task_init(void *area)
{
}
void fpu_save(void *area)
{
}
void fpu_restore(void *area)
{
}
struct tss tss;
void task_kernel_stack_init(const struct task *task)
{
}
void task_kernel_stack_check(const struct task *task)
{
}
struct elf_header *elf_header(struct elf_file *file)
{
    return 0;
}
void print(const char *str)
{
}

static int panic_armed;
static jmp_buf panic_jump, dispatch_jump;
void PANIC(const char *msg, const char *file, int line)
{
    if (panic_armed)
        longjmp(panic_jump, 1);
    printf("PANIC: %s", msg);
    exit(3);
}

// ---- the test tasks ----

#define NT 5 // tasks that block; the one after them (the runner) stays in ring 3
#define NQ 2
#define STACK_BYTES 65536

static struct process procs[NT + 1];
static struct task *t[NT + 1];
static struct wait_queue q[NQ];
static ucontext_t ctx[NT], driver_ctx;
static char *stacks[NT];

// What the next round of task i does, and what the last one did.
static struct
{
    int queue, timed;
    uint32_t deadline;
} plan[NT];
static int result[NT], record_ok[NT], seen_current[NT];
static int syscall_nr; // the "current syscall": the record the kernel saves and restores around a block

static struct registers *dispatched; // the ring-3 task the scheduler picked
static int resumed_id;               // the blocked task it resumed instead
static int idle_armed, idle_calls;
static uint32_t now;

static int id_of(const struct task *task)
{
    for (int i = 0; i <= NT; i++)
    {
        if (t[i] == task)
        {
            return i;
        }
    }
    return -1;
}

void syscall_record_save(struct syscall_record *record)
{
    record->nr = syscall_nr;
}
void syscall_record_restore(const struct syscall_record *record)
{
    syscall_nr = record->nr;
}

// task.asm: save where the task stops (an address inside its own slot) and leave for the scheduler.
void task_block_switch(uint32_t *save)
{
    int i = id_of(current_task);
    *save = task_kernel_stack_top(current_task) - 0x100;
    swapcontext(&ctx[i], &driver_ctx);
}

// task.asm: continue the task that saved esp, until it parks again.
void task_kernel_resume(uint32_t esp)
{
    int i = (RORTHOX_KERNEL_TSS_STACK_TOP - esp) / TASK_KERNEL_STACK_SIZE;
    resumed_id = i;
    swapcontext(&driver_ctx, &ctx[i]);
    longjmp(dispatch_jump, 1);
}

void task_return(struct registers *regs)
{
    dispatched = regs;
    longjmp(dispatch_jump, 1);
}

// The idle loop in task_schedule: each call stands for one halt that ends with a PIT tick.
void IRQ_ON_AND_PAUSE(void)
{
    if (!idle_armed || ++idle_calls > 1000)
        exit(5);
    task_wake_sleepers(++now);
}

static void body(int i)
{
    for (;;)
    {
        syscall_nr = 100 + i;
        uint32_t deadline = plan[i].deadline;
        int res = wait_queue_block(&q[plan[i].queue], plan[i].timed ? &deadline : NULL);
        result[i] = res;
        record_ok[i] = syscall_nr == 100 + i;
        seen_current[i] = current_task == t[i];
        // Back in ring 3: a program waiting for its next round.
        t[i]->state = TASK_WAIT_KEY;
        swapcontext(&ctx[i], &driver_ctx);
    }
}

static void setup(void)
{
    kalloc_init();
    task_head = task_tail = current_task = NULL;
    memset(plan, 0, sizeof(plan));
    for (int i = 0; i < NQ; i++)
    {
        wait_queue_init(&q[i]);
    }
    for (int i = 0; i <= NT; i++)
    {
        procs[i].id = i;
        procs[i].filetype = PROCESS_FILETYPE_BINARY;
        t[i] = task_new(&procs[i]);
        if (IS_ERR(t[i]) || !t[i])
        {
            printf("task_new failed\n");
            exit(1);
        }
        task_publish(t[i]);
        if (i < NT)
        {
            result[i] = -1;
            t[i]->state = TASK_WAIT_KEY;
            stacks[i] = malloc(STACK_BYTES);
            getcontext(&ctx[i]);
            ctx[i].uc_stack.ss_sp = stacks[i];
            ctx[i].uc_stack.ss_size = STACK_BYTES;
            ctx[i].uc_link = &driver_ctx;
            makecontext(&ctx[i], (void (*)(void))body, 1, i);
        }
    }
    current_task = t[NT];
    now = 0;
    idle_armed = idle_calls = 0;
}

// Task i runs one round now: it blocks on queue qi (with a deadline if timed).
static void start(int i, int qi, int timed, uint32_t deadline)
{
    plan[i].queue = qi;
    plan[i].timed = timed;
    plan[i].deadline = deadline;
    t[i]->state = TASK_RUNNABLE;
    current_task = t[i];
    swapcontext(&driver_ctx, &ctx[i]);
}

// Runs the scheduler once: either a ring-3 task is picked (returns -1) or a blocked one resumes
// (returns its id, after it parked again).
static int schedule_once(void)
{
    volatile int id = -1;
    dispatched = NULL;
    resumed_id = -1;
    current_task = NULL; // from the head: the order among woken tasks is the list order
    if (!setjmp(dispatch_jump))
    {
        task_schedule();
    }
    id = dispatched ? -1 : resumed_id;
    return id;
}

// ---- the model ----

enum
{
    PARKED,
    BLOCKED,
    PENDING
}; // PENDING: woken or timed out, not resumed yet

static struct
{
    int count[NQ], list[NQ][NT];
    int state[NT], queue[NT], timed[NT], expect[NT];
    uint32_t deadline[NT];
} m;

static char message[200];
#define FAIL(...) (snprintf(message, sizeof(message), __VA_ARGS__), 1)

static int model_remove(int qi, int task)
{
    int k = 0;
    while (m.list[qi][k] != task)
    {
        k++;
    }
    for (; k + 1 < m.count[qi]; k++)
    {
        m.list[qi][k] = m.list[qi][k + 1];
    }
    m.count[qi]--;
    return 0;
}

static int check_structure(void)
{
    for (int qi = 0; qi < NQ; qi++)
    {
        struct task *at = q[qi].head;
        for (int k = 0; k < m.count[qi]; k++)
        {
            if (at != t[m.list[qi][k]])
            {
                return FAIL("queue %d: place %d holds task %d, expected %d", qi, k, id_of(at), m.list[qi][k]);
            }
            at = at->wait_next;
        }
    }
    for (int i = 0; i < NT; i++)
    {
        struct task *k = t[i];
        if (m.state[i] == BLOCKED &&
            (k->state != TASK_BLOCKED || k->waiting_on != &q[m.queue[i]] || k->kernel_esp == 0))
        {
            return FAIL("task %d should be blocked on queue %d (state %d, queue %p, esp %#x)", i, m.queue[i], k->state,
                        (void *)k->waiting_on, k->kernel_esp);
        }
        if (m.state[i] == PENDING && (k->state != TASK_RUNNABLE || k->waiting_on || k->kernel_esp == 0))
        {
            return FAIL("task %d should be woken and not resumed yet (state %d, queue %p, esp %#x)", i, k->state,
                        (void *)k->waiting_on, k->kernel_esp);
        }
        if (m.state[i] == PARKED && (k->state != TASK_WAIT_KEY || k->waiting_on || k->kernel_esp))
        {
            return FAIL("task %d should be in ring 3 (state %d, queue %p, esp %#x)", i, k->state, (void *)k->waiting_on,
                        k->kernel_esp);
        }
    }
    if (t[NT]->waiting_on || t[NT]->kernel_esp)
    {
        return FAIL("the runner changed");
    }
    if (kalloc_poison_errors() || kalloc_bad_frees())
    {
        return FAIL("a freed task was written to, or a bad kfree");
    }
    return 0;
}

// The steps. Each does the call and the same to the model, then checks. 0 = ok.
static int op_start(int i, int qi, int timed, uint32_t delay)
{
    uint32_t deadline = now + delay;
    start(i, qi, timed, deadline);
    m.list[qi][m.count[qi]++] = i;
    m.state[i] = BLOCKED;
    m.queue[i] = qi;
    m.timed[i] = timed;
    m.deadline[i] = deadline;
    return check_structure();
}

static int op_wake_one(int qi)
{
    int want = m.count[qi] ? m.list[qi][0] : -1;
    struct task *got = wake_up_one(&q[qi]);
    if (got != (want < 0 ? NULL : t[want]))
    {
        return FAIL("wake_up_one(queue %d) gave task %d, expected %d", qi, id_of(got), want);
    }
    if (want >= 0)
    {
        model_remove(qi, want);
        m.state[want] = PENDING;
        m.expect[want] = WAIT_WOKEN;
    }
    return check_structure();
}

static int op_wake_all(int qi)
{
    int want = m.count[qi];
    int got = wake_up_all(&q[qi]);
    if (got != want)
    {
        return FAIL("wake_up_all(queue %d) woke %d, expected %d", qi, got, want);
    }
    while (m.count[qi])
    {
        int i = m.list[qi][0];
        model_remove(qi, i);
        m.state[i] = PENDING;
        m.expect[i] = WAIT_WOKEN;
    }
    return check_structure();
}

static int op_tick(uint32_t advance)
{
    now += advance;
    task_wake_sleepers(now);
    for (int i = 0; i < NT; i++)
    {
        if (m.state[i] == BLOCKED && m.timed[i] && (uint32_t)(now - m.deadline[i]) < 0x80000000U)
        {
            model_remove(m.queue[i], i);
            m.state[i] = PENDING;
            m.expect[i] = WAIT_TIMED_OUT;
        }
    }
    return check_structure();
}

// Runs the scheduler until it picks the runner: every woken task must resume once, no blocked
// one, and each gets what wait_queue_block should return.
static int op_schedule(void)
{
    int pending = 0, seen[NT] = {0};
    for (int i = 0; i < NT; i++)
    {
        pending += m.state[i] == PENDING;
    }
    for (int round = 0; round <= pending; round++)
    {
        int id = schedule_once();
        if (id < 0)
        {
            if (dispatched != &t[NT]->registers)
            {
                return FAIL("the scheduler ran a ring-3 task that is not the runner");
            }
            if (round != pending)
            {
                return FAIL("the scheduler gave up after %d of %d woken tasks", round, pending);
            }
            return check_structure();
        }
        if (id >= NT || m.state[id] != PENDING || seen[id]++)
        {
            return FAIL("the scheduler resumed task %d, which was not waiting to resume", id);
        }
        if (result[id] != m.expect[id] || !record_ok[id] || !seen_current[id])
        {
            return FAIL("task %d resumed with result %d (expected %d), syscall record %s, current task %s", id,
                        result[id], m.expect[id], record_ok[id] ? "kept" : "lost", seen_current[id] ? "itself" : "another");
        }
        m.state[id] = PARKED;
    }
    return FAIL("the scheduler resumed more tasks than were woken");
}

// ---- the cases ----

static void model_reset(void)
{
    memset(&m, 0, sizeof(m));
}

#define STEP(x)                      \
    do                               \
    {                                \
        if (x)                       \
        {                            \
            printf("%s\n", message); \
            return 1;                \
        }                            \
    } while (0)

static int fifo_case(void)
{
    static const int orders[][NT] = {{0, 1, 2, 3, 4}, {4, 3, 2, 1, 0}, {2, 0, 4, 1, 3}, {1, 3, 0, 4, 2}};
    for (unsigned o = 0; o < 4; o++)
    {
        for (int n = 1; n <= NT; n++)
        {
            setup();
            model_reset();
            for (int k = 0; k < n; k++)
            {
                STEP(op_start(orders[o][k], 0, 0, 0));
            }
            for (int k = 0; k < n; k++)
            {
                STEP(op_wake_one(0));
            }
            STEP(op_wake_one(0)); // empty: NULL
            STEP(op_schedule());
            // The queue is reusable, and a task that blocks again goes behind the ones already there.
            STEP(op_start(orders[o][n - 1], 0, 0, 0));
            if (n > 1)
            {
                STEP(op_start(orders[o][0], 0, 0, 0));
                STEP(op_wake_one(0));
            }
            STEP(op_wake_one(0));
            STEP(op_schedule());
        }
    }
    // An initialised queue and the static initialiser are the same empty queue.
    static struct wait_queue fresh = WAIT_QUEUE_INIT;
    setup();
    if (wake_up_one(&fresh) || wake_up_all(&fresh) || fresh.head || fresh.tail)
    {
        printf("an empty queue is not empty\n");
        return 1;
    }
    return 0;
}

static int all_case(void)
{
    setup();
    model_reset();
    STEP(op_wake_all(0)); // empty queue: 0
    STEP(op_start(3, 0, 0, 0));
    STEP(op_start(0, 1, 0, 0));
    STEP(op_start(4, 0, 1, 50));
    STEP(op_start(1, 0, 0, 0));
    STEP(op_start(2, 1, 0, 0));
    STEP(op_wake_all(0));
    STEP(op_wake_all(0));
    STEP(op_schedule());
    // Queue 1 kept its tasks, in order, and they are still woken one at a time.
    STEP(op_start(3, 1, 0, 0));
    STEP(op_wake_one(1));
    STEP(op_wake_all(1));
    STEP(op_schedule());
    return 0;
}

static int deadline_case(int rotation, uint32_t start_now)
{
    // Queue 0, front to back: tasks 0 and 1 (timed, the first two of the rotated deadlines), 2 (no
    // deadline), 3 (timed, the third). Queue 1: task 4 (timed, 15). Every tick makes one more task
    // due, so the head, a middle task and the tail each leave their queue by a deadline in some
    // rotation.
    static const uint32_t delays[3][3] = {{30, 10, 20}, {10, 20, 30}, {20, 30, 10}};
    const uint32_t *d = delays[rotation];
    setup();
    model_reset();
    now = start_now;
    STEP(op_start(0, 0, 1, d[0]));
    STEP(op_start(1, 0, 1, d[1]));
    STEP(op_start(2, 0, 0, 0));
    STEP(op_start(3, 0, 1, d[2]));
    STEP(op_start(4, 1, 1, 15));
    STEP(op_tick(9)); // nothing due yet
    STEP(op_schedule());
    STEP(op_tick(1)); // 10
    STEP(op_schedule());
    STEP(op_tick(5)); // 15: the task on queue 1
    STEP(op_schedule());
    STEP(op_tick(5)); // 20
    STEP(op_schedule());
    STEP(op_tick(10)); // 30
    STEP(op_schedule());
    // Only the task without a deadline is left on queue 0.
    STEP(op_start(0, 0, 0, 0)); // behind it
    STEP(op_wake_one(0));
    STEP(op_wake_one(0));
    STEP(op_schedule());
    return 0;
}

static int queues_case(void)
{
    setup();
    model_reset();
    STEP(op_start(0, 0, 0, 0));
    STEP(op_start(1, 1, 0, 0));
    STEP(op_start(2, 0, 0, 0));
    STEP(op_start(3, 1, 1, 5));
    STEP(op_start(4, 0, 0, 0));
    STEP(op_wake_one(1));
    STEP(op_wake_all(0));
    STEP(op_schedule());
    STEP(op_tick(5));
    STEP(op_schedule());
    return 0;
}

static int resume_case(void)
{
    // Tasks 0, 1 and 2 blocked: the scheduler picks the runner, never a blocked task.
    setup();
    model_reset();
    STEP(op_start(0, 0, 0, 0));
    STEP(op_start(1, 0, 1, 1000));
    STEP(op_start(2, 1, 0, 0));
    STEP(op_schedule()); // nothing woken: the runner
    // Wake the middle task only: it resumes, the others do not, the syscall records are each their own.
    syscall_nr = 7;
    STEP(op_wake_one(1));
    STEP(op_schedule());
    STEP(op_wake_one(0));
    STEP(op_tick(1000));
    STEP(op_schedule());
    return 0;
}

static int idle_case(void)
{
    setup();
    model_reset();
    t[NT]->state = TASK_WAIT_KEY; // nothing runs in ring 3: every task waits
    now = 0xFFFFFFFDu;            // the deadlines wrap past 2^32
    STEP(op_start(0, 0, 1, 3));
    STEP(op_start(1, 0, 1, 5));
    STEP(op_start(2, 0, 0, 0));
    idle_armed = 1;
    kernel_pages = 0;
    int first = schedule_once();
    if (first != 0 || idle_calls != 3 || result[0] != WAIT_TIMED_OUT || kernel_pages < 1)
    {
        printf("first deadline: task %d resumed after %d halts with result %d (expected task 0, 3, timed out)\n",
               first, idle_calls, result[0]);
        return 1;
    }
    m.state[0] = PARKED;
    model_remove(0, 0);
    int second = schedule_once();
    if (second != 1 || idle_calls != 5 || result[1] != WAIT_TIMED_OUT)
    {
        printf("second deadline: task %d resumed after %d halts with result %d (expected task 1, 5, timed out)\n",
               second, idle_calls, result[1]);
        return 1;
    }
    m.state[1] = PARKED;
    model_remove(0, 1);
    STEP(check_structure());
    // Task 2 has no deadline: it waits for its wake_up and then needs no halt.
    STEP(op_wake_one(0));
    int third = schedule_once();
    if (third != 2 || idle_calls != 5 || result[2] != WAIT_WOKEN)
    {
        printf("woken task: task %d resumed after %d halts with result %d (expected task 2, none more, woken)\n", third,
               idle_calls, result[2]);
        return 1;
    }
    return 0;
}

static int random_case(int seed)
{
    static const uint32_t starts[] = {0, 1000, 0xFFFFFFF0u, 0x7FFFFFF0u};
    unsigned long x = 0x9E3779B9UL * (seed + 1);
#define RND(n) (x ^= x << 13, x ^= x >> 7, x ^= x << 17, (int)((x >> 8) % (n)))
    setup();
    model_reset();
    now = starts[seed % 4];
    for (int step = 0; step < 60; step++)
    {
        int r = RND(100), qi = RND(NQ), i = RND(NT);
        int bad = 0;
        if (r < 40)
        {
            for (int k = 0; k < NT && m.state[i] != PARKED; k++)
            {
                i = (i + 1) % NT;
            }
            if (m.state[i] == PARKED)
            {
                bad = op_start(i, qi, RND(2), 1 + RND(40));
            }
        }
        else if (r < 58)
        {
            bad = op_wake_one(qi);
        }
        else if (r < 64)
        {
            bad = op_wake_all(qi);
        }
        else if (r < 82)
        {
            bad = op_tick(RND(25));
        }
        else
        {
            bad = op_schedule();
        }
        if (bad)
        {
            printf("seed %d step %d: %s\n", seed, step, message);
            return 1;
        }
    }
    return 0;
}

// ---- asserts: each must stop the kernel ----

static void block_without_current(void)
{
    setup();
    current_task = NULL;
    wait_queue_block(&q[0], NULL);
}

static void block_twice(void)
{
    setup();
    model_reset();
    op_start(0, 0, 0, 0);
    current_task = t[0]; // the task is on queue 0: blocking it again, on another queue
    wait_queue_block(&q[1], NULL);
}

static void block_sleeping_task(void)
{
    setup();
    t[0]->state = TASK_SLEEPING;
    current_task = t[0];
    wait_queue_block(&q[0], NULL);
}

static void task_block_no_current(void)
{
    setup();
    current_task = NULL;
    task_block(NULL);
}

static void free_blocked(void)
{
    setup();
    model_reset();
    op_start(1, 0, 0, 0);
    task_free(t[1]);
}

static void free_woken(void)
{
    setup();
    model_reset();
    op_start(1, 0, 0, 0);
    op_wake_one(0);
    task_free(t[1]); // off the queue, but its kernel stack still holds the frames
}

static void discard_blocked(void)
{
    setup();
    model_reset();
    op_start(1, 0, 0, 0);
    task_discard(t[1]);
}

static void enter_user_blocked(void)
{
    setup();
    model_reset();
    op_start(1, 0, 0, 0);
    task_enter_user(t[1]);
}

static void enter_user_woken(void)
{
    setup();
    model_reset();
    op_start(1, 0, 0, 0);
    op_wake_one(0); // runnable again, but it resumes inside the kernel, not in ring 3
    task_enter_user(t[1]);
}

static void next_from_blocked(void)
{
    setup();
    model_reset();
    op_start(1, 0, 0, 0);
    current_task = t[1];
    task_next();
}

// How many queues the task is linked into (a task is on at most one, also in the instant before a stop).
static int on_queues(const struct task *task)
{
    int n = 0;
    for (int qi = 0; qi < NQ; qi++)
    {
        struct task *at = q[qi].head;
        for (int k = 0; at && k < 20; k++, at = at->wait_next)
        {
            n += at == task;
        }
    }
    return n;
}

static int block_twice_after(void)
{
    if (on_queues(t[0]) != 1)
    {
        printf("the stop came with the task on %d queues\n", on_queues(t[0]));
        return 1;
    }
    return 0;
}

static int panics(void (*fn)(void), int (*after)(void))
{
    panic_armed = 1;
    if (!setjmp(panic_jump))
    {
        if (!setjmp(dispatch_jump))
        {
            fn();
        }
        printf("it did not stop the kernel\n");
        return 1;
    }
    return after ? after() : 0;
}

static int assert_case(int n)
{
    static void (*const cases[])(void) = {block_without_current, block_twice, block_sleeping_task, task_block_no_current,
                                          free_blocked, free_woken, discard_blocked, enter_user_blocked,
                                          enter_user_woken, next_from_blocked};
    static const char *const names[] = {"no current task", "a task on a queue blocks again", "a sleeping task blocks",
                                        "task_block with no current task", "free a blocked task",
                                        "free a woken task", "discard a blocked task", "ring 3 with a blocked task",
                                        "ring 3 with a woken task", "task_next from a blocked task"};
    int bad = panics(cases[n], n == 1 ? block_twice_after : NULL);
    if (bad)
    {
        printf("assert case: %s\n", names[n]);
    }
    return bad;
}

// ---- driver ----

static int run(int (*fn)(int), int arg)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0)
    {
        perror("fork");
        exit(2);
    }
    if (pid == 0)
    {
        int rc = fn(arg);
        fflush(stdout);
        _exit(rc);
    }
    int status;
    waitpid(pid, &status, 0);
    if (WIFSIGNALED(status))
    {
        printf("crashed (signal %d)\n", WTERMSIG(status));
    }
    else if (WIFEXITED(status) && WEXITSTATUS(status) > 1)
    {
        printf("stopped (status %d)\n", WEXITSTATUS(status));
    }
    return !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static int fifo(int a)
{
    return fifo_case();
}
static int all(int a)
{
    return all_case();
}
static int deadline(int a)
{
    return deadline_case(a >> 1, (a & 1) ? 0xFFFFFFF0u : 0);
}
static int queues(int a)
{
    return queues_case();
}
static int resume(int a)
{
    return resume_case();
}
static int idle(int a)
{
    return idle_case();
}

static void exit_warm(void)
{
}

int main(void)
{
    // ASan prints its swapcontext warning once per process: let the parent print it, not each case.
    static ucontext_t warm, warm_from;
    static char warm_stack[STACK_BYTES];
    getcontext(&warm);
    warm.uc_stack.ss_sp = warm_stack;
    warm.uc_stack.ss_size = sizeof(warm_stack);
    warm.uc_link = &warm_from;
    makecontext(&warm, (void (*)(void))exit_warm, 0);
    swapcontext(&warm_from, &warm);
    fflush(stderr);
    int failed = 0;
    struct
    {
        const char *name;
        int (*fn)(int);
        int first, count;
    } groups[] = {
        {"fifo", fifo, 0, 1},
        {"all", all, 0, 1},
        {"deadline", deadline, 0, 6},
        {"queues", queues, 0, 1},
        {"resume", resume, 0, 1},
        {"idle", idle, 0, 1},
        {"random", random_case, 0, 1200},
        {"asserts", assert_case, 0, 10},
    };
    for (unsigned g = 0; g < sizeof(groups) / sizeof(groups[0]); g++)
    {
        int bad = 0;
        for (int k = 0; k < groups[g].count; k++)
        {
            bad += run(groups[g].fn, groups[g].first + k);
        }
        printf("  %s: %d cases, %d failed\n", groups[g].name, groups[g].count, bad);
        failed += bad;
    }
    printf("wait-queue host check: %d cases failed\n", failed);
    return failed != 0;
}
