/*
 * Host check of the interrupt counters and the spurious IRQ 7/15 rule, for scripts/tests/irq-spurious.sh: the
 * real interrupt_handler (kernel/interrupt/interrupt.c) and the real kernel/arch/x86/idt/pic.c on a model of the two 8259As.
 * The model sees every port access (writes to 0x20/0xA0, reads from them) and answers a read of the
 * command port with the in-service register only while OCW3 0x0B is selected (0x0A selects the request
 * register again, which answers 0xFF here, so a read without OCW3 never looks like "IR7 not in service").
 *
 *   hot       vectors 0x20-0x26 and 0x28-0x2E: one EOI (slave first for 0x28-0x2E, then master), no
 *             port read, no OCW3; the line's counter goes up by 1 and no other counter changes
 *   real7     IRQ 7 with IR7 in service: OCW3 0x0B to 0x20, a read of 0x20, OCW3 0x0A to 0x20, all
 *             before the one EOI (master); the callback runs; irq_count[7] + 1, no spurious count
 *   real15    the same on the slave (0xA0), EOI slave then master; irq_count[15] + 1
 *   spur7     IRQ 7 with IR7 not in service: the ISR read and 0x0A written back, no EOI at all, no callback,
 *             irq_count[7] unchanged, spurious_irq7 + 1; from ring 3 the task's page directory still comes back
 *   spur15    IRQ 15 with IR7 of the slave not in service: the ISR read on the slave, 0x0A written back, an EOI
 *             to the master only, no callback, irq_count[15] unchanged, spurious_irq15 + 1, task_page from ring 3
 *   order     kernel_page runs before the counter changes, and a callback sees its line already counted
 *   other     vectors 0x30, 0x7F, 0x81 and 0xFF (past the PICs' 16) change no counter, send no EOI and touch no
 *             PIC port; the callback still runs
 *   wrap      a counter at 0xFFFFFFFF wraps to 0, the others stay
 *   snapshot  pic_irq_counts copies all 16 counters
 *
 * Each case runs from ring 3 and from ring 0 (the idle loop). Prints "  <case>: <n> checks, <failed> failed" and
 * "irq-spurious host check: <failed> of <cases> cases failed".
 */
#include <setjmp.h>
#include "interrupt/interrupt.c"
#include "idt/pic.c"
#include "host.h"

void *mmap(void *addr, unsigned long length, int prot, int flags, int fd, long offset);
int mprotect(void *addr, unsigned long length, int prot);
#define HOST_PROT_NONE 0
#define HOST_PROT_RW 3
#define HOST_MAP_PRIVATE_ANON 0x22

/* ---- the model of the PICs, and everything the dispatcher did, in order ---- */

enum kind
{
    K_KERNEL_PAGE,
    K_SAVE,
    K_CALLBACK,
    K_TASK_PAGE,
    K_OUT,
    K_IN,
    K_OTHER_PORT
};
struct event
{
    enum kind kind;
    unsigned port, value;
    uint32_t count; /* the line's counter at that moment */
};
static struct event events[64];
static int event_count;
static uint32_t watched; /* the counter the events record: irq_count[watched] */
static int watch_spurious;

static void event(enum kind kind, unsigned port, unsigned value)
{
    if (event_count < 64)
    {
        events[event_count++] = (struct event){kind, port, value, irq_count[watched]};
    }
}

static unsigned char isr[2]; /* what the in-service registers hold: master, slave */
static int isr_selected[2];  /* OCW3 0x0B is the last one written */

void outb(unsigned short port, unsigned char value)
{
    if (port == 0x20 || port == 0xA0)
    {
        if (value == 0x0B)
        {
            isr_selected[port == 0xA0] = 1;
        }
        else if (value == 0x0A)
        {
            isr_selected[port == 0xA0] = 0;
        }
        event(K_OUT, port, value);
        return;
    }
    event(K_OTHER_PORT, port, value);
}

unsigned char insb(unsigned short port)
{
    event(K_IN, port, 0);
    if (port != 0x20 && port != 0xA0)
    {
        return 0xFF;
    }
    return isr_selected[port == 0xA0] ? isr[port == 0xA0] : 0xFF;
}

static uint32_t counter_at_kernel_page;
static uint32_t counter_in_callback;
void kernel_page()
{
    counter_at_kernel_page = irq_count[watched];
    event(K_KERNEL_PAGE, 0, 0);
}
int irqs_disabled(void)
{
    return 1;
}
int task_page()
{
    event(K_TASK_PAGE, 0, 0);
    return 0;
}
void task_current_save_state(struct interrupt_frame *frame)
{
    event(K_SAVE, 0, 0);
}
void task_next()
{
}
struct task *task_current()
{
    return 0;
}
static void callback(struct interrupt_frame *frame)
{
    counter_in_callback = irq_count[watched];
    event(K_CALLBACK, 0, 0);
}

/* ---- checking ---- */

static int checks, failed, cases, total_failed, current_ring;

static void expect(int ok, const char *what, int vector, int ring)
{
    checks++;
    if (!ok)
    {
        failed++;
        printf("  FAIL %s (vector 0x%x, ring %d)\n", what, vector, ring);
        for (int i = 0; i < event_count; i++)
        {
            printf("    event %d: kind %d port 0x%x value 0x%x\n", i, events[i].kind, events[i].port, events[i].value);
        }
    }
}

static void end_case(const char *name)
{
    cases++;
    total_failed += failed != 0;
    printf("  %s-%d: %d checks, %d failed\n", name, current_ring, checks, failed);
}

static int count_kind(enum kind kind)
{
    int n = 0;
    for (int i = 0; i < event_count; i++)
    {
        n += events[i].kind == kind;
    }
    return n;
}

/* The writes to the EOI value 0x20 of the two command ports, in order, as "m" and "s". */
static const char *eois(void)
{
    static char text[8];
    int n = 0;
    for (int i = 0; i < event_count; i++)
    {
        if (events[i].kind == K_OUT && events[i].value == 0x20)
        {
            text[n++] = events[i].port == 0xA0 ? 's' : 'm';
        }
    }
    text[n] = 0;
    return text;
}

static int text_same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        a++;
        b++;
    }
    return *a == *b;
}

/* The index of the first event of the kind (and port, value), or -1. */
static int find_event(int from, enum kind kind, unsigned port, unsigned value)
{
    for (int i = from; i < event_count; i++)
    {
        if (events[i].kind == kind && events[i].port == port && (kind != K_OUT || events[i].value == value))
        {
            return i;
        }
    }
    return -1;
}

static int first_eoi(void)
{
    for (int i = 0; i < event_count; i++)
    {
        if (events[i].kind == K_OUT && events[i].value == 0x20)
        {
            return i;
        }
    }
    return event_count;
}

/* The ISR read of the PIC at port: OCW3 0x0B, then a read, then OCW3 0x0A, before any EOI. */
static int isr_read_before_eoi(unsigned port)
{
    int a = find_event(0, K_OUT, port, 0x0B);
    int b = a < 0 ? -1 : find_event(a + 1, K_IN, port, 0);
    int c = b < 0 ? -1 : find_event(b + 1, K_OUT, port, 0x0A);
    return a >= 0 && b > a && c > b && c < first_eoi();
}

static int ocw3_writes(void)
{
    int n = 0;
    for (int i = 0; i < event_count; i++)
    {
        n += events[i].kind == K_OUT && (events[i].value == 0x0A || events[i].value == 0x0B);
    }
    return n;
}

static struct interrupt_frame *ring0_frame(void)
{
    unsigned char *pages = mmap(0, 8192, HOST_PROT_RW, HOST_MAP_PRIVATE_ANON, -1, 0);
    if (pages == (void *)-1 || mprotect(pages + 4096, 4096, HOST_PROT_NONE))
    {
        perror("mmap");
        exit(2);
    }
    struct interrupt_frame *frame = (struct interrupt_frame *)(pages + 4096 - 48);
    frame->cs = 0x08;
    frame->flags = 0x202;
    return frame;
}

static uint32_t before[RORTHOX_IRQ_LINES];
static uint32_t spurious_before[2];

/* One interrupt through the dispatcher from ring 3 (ring = 3) or ring 0. isr7: IR7 of the PIC in service. */
static void irq(int vector, int ring, int with_callback, int isr7)
{
    static struct interrupt_frame *idle;
    struct interrupt_frame user = {.cs = 0x1b, .flags = 0x202, .esp = 0x3ff000, .ss = 0x23};
    if (!idle)
    {
        idle = ring0_frame();
    }
    watched = vector >= 0x20 && vector < 0x30 ? vector - 0x20 : 0;
    isr[0] = isr[1] = isr7 ? 0x80 : 0x00;
    isr_selected[0] = isr_selected[1] = 0;
    event_count = 0;
    counter_at_kernel_page = counter_in_callback = 0xdeadbeef;
    for (int i = 0; i < RORTHOX_IRQ_LINES; i++)
    {
        before[i] = irq_count[i];
    }
    spurious_before[0] = spurious_irq7;
    spurious_before[1] = spurious_irq15;
    if (vector >= 0 && vector < RORTHOX_TOTAL_INTERRUPTS)
    {
        interrupt_callbacks[vector] = with_callback ? callback : 0;
    }
    interrupt_handler(vector, ring == 3 ? &user : idle, 0);
    interrupt_callbacks[vector] = 0;
}

/* Only the line `only` (or none, -1) changed its counter, by `by`. */
static int counters_changed_only(int only, uint32_t by)
{
    for (int i = 0; i < RORTHOX_IRQ_LINES; i++)
    {
        if (irq_count[i] != before[i] + (i == only ? by : 0))
        {
            return 0;
        }
    }
    return 1;
}

static int spurious_unchanged(void)
{
    return spurious_irq7 == spurious_before[0] && spurious_irq15 == spurious_before[1];
}

int main(void)
{
    for (int ring = 3; ring >= 0; ring -= 3)
    {
        current_ring = ring;
        /* hot path */
        checks = failed = 0;
        for (int line = 0; line < 16; line++)
        {
            if (line == 7 || line == 15)
            {
                continue;
            }
            int vector = (line < 8 ? RORTHOX_PIC_MASTER_VECTOR_BASE + line : RORTHOX_PIC_SLAVE_VECTOR_BASE + line - 8);
            irq(vector, ring, 1, 0);
            expect(counters_changed_only(line, 1) && spurious_unchanged(), "the line's counter, and no other, went up by 1", vector, ring);
            expect(count_kind(K_IN) == 0 && ocw3_writes() == 0, "no port read and no OCW3 on the hot path", vector, ring);
            expect(text_same(eois(), line < 8 ? "m" : "sm"), "one EOI, slave before master", vector, ring);
            expect(count_kind(K_CALLBACK) == 1 && counter_in_callback == before[line] + 1,
                   "the callback ran and saw its line counted", vector, ring);
            expect(count_kind(K_TASK_PAGE) == (ring == 3), "task_page from ring 3 only", vector, ring);
            expect(count_kind(K_OTHER_PORT) == 0, "no other port", vector, ring);
        }
        end_case("hot");

        /* a real IRQ 7 and 15 */
        for (int slave = 0; slave < 2; slave++)
        {
            checks = failed = 0;
            int vector = slave ? RORTHOX_PIC_SLAVE_VECTOR_BASE + 7 : RORTHOX_PIC_MASTER_VECTOR_BASE + 7;
            unsigned port = slave ? 0xA0 : 0x20;
            int line = slave ? 15 : 7;
            irq(vector, ring, 1, 1);
            expect(isr_read_before_eoi(port), "OCW3 0x0B, a read, OCW3 0x0A, all before the EOI", vector, ring);
            expect(find_event(0, K_IN, slave ? 0x20 : 0xA0, 0) < 0, "only that PIC's ISR is read", vector, ring);
            expect(text_same(eois(), slave ? "sm" : "m"), "a real IRQ gets its EOIs", vector, ring);
            expect(counters_changed_only(line, 1) && spurious_unchanged(), "irq_count of the line up by 1, no spurious count", vector, ring);
            expect(count_kind(K_CALLBACK) == 1, "the callback ran", vector, ring);
            expect(count_kind(K_TASK_PAGE) == (ring == 3), "task_page from ring 3 only", vector, ring);
            end_case(slave ? "real15" : "real7");
        }

        /* a spurious IRQ 7 and 15 */
        for (int slave = 0; slave < 2; slave++)
        {
            checks = failed = 0;
            int vector = slave ? RORTHOX_PIC_SLAVE_VECTOR_BASE + 7 : RORTHOX_PIC_MASTER_VECTOR_BASE + 7;
            unsigned port = slave ? 0xA0 : 0x20;
            int line = slave ? 15 : 7;
            irq(vector, ring, 1, 0);
            expect(find_event(0, K_OUT, port, 0x0B) >= 0 && find_event(0, K_IN, port, 0) >= 0, "the ISR was read", vector, ring);
            expect(isr_selected[slave] == 0 && find_event(0, K_OUT, port, 0x0A) > find_event(0, K_IN, port, 0),
                   "OCW3 0x0A written back after the read", vector, ring);
            expect(text_same(eois(), slave ? "m" : ""), slave ? "EOI to the master only" : "no EOI at all", vector, ring);
            expect(count_kind(K_CALLBACK) == 0 && count_kind(K_SAVE) == 0, "no callback, no task state saved", vector, ring);
            expect(counters_changed_only(-1, 0), "irq_count unchanged", vector, ring);
            expect((slave ? spurious_irq15 == spurious_before[1] + 1 && spurious_irq7 == spurious_before[0]
                          : spurious_irq7 == spurious_before[0] + 1 && spurious_irq15 == spurious_before[1]),
                   "only its own spurious counter went up by 1", vector, ring);
            expect(count_kind(K_TASK_PAGE) == (ring == 3), "the task's page directory comes back from ring 3", vector, ring);
            expect(count_kind(K_KERNEL_PAGE) == 1 && events[0].kind == K_KERNEL_PAGE, "kernel_page first", vector, ring);
            (void)line;
            end_case(slave ? "spur15" : "spur7");
        }

        /* the order of kernel_page and the counter */
        checks = failed = 0;
        for (int vector = 0x20; vector < 0x30; vector++)
        {
            if (vector == 0x27 || vector == 0x2F)
            {
                continue;
            }
            irq(vector, ring, 1, 0);
            expect(counter_at_kernel_page == before[vector - 0x20], "kernel_page runs before the counter changes", vector, ring);
        }
        end_case("order");

        /* vectors no PIC sends */
        checks = failed = 0;
        static const int others[] = {0x30, 0x7F, 0x81, 0xFF};
        for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++)
        {
            irq(others[i], ring, 1, 1);
            expect(counters_changed_only(-1, 0) && spurious_unchanged(), "no counter changed", others[i], ring);
            expect(count_kind(K_OUT) == 0 && count_kind(K_IN) == 0, "no PIC access", others[i], ring);
            expect(count_kind(K_CALLBACK) == 1, "the callback ran", others[i], ring);
        }
        end_case("other");

        /* wrap */
        checks = failed = 0;
        irq_count[1] = 0xFFFFFFFFu;
        irq(RORTHOX_PIC_MASTER_VECTOR_BASE + 1, ring, 0, 0);
        expect(irq_count[1] == 0 && irq_count[0] == before[0] && irq_count[2] == before[2], "0xFFFFFFFF wraps to 0, the others stay", 0x21, ring);
        end_case("wrap");

        /* snapshot */
        checks = failed = 0;
        for (int i = 0; i < RORTHOX_IRQ_LINES; i++)
        {
            irq_count[i] = 1000 + i * 7;
        }
        uint32_t snap[RORTHOX_IRQ_LINES];
        pic_irq_counts(snap);
        int same = 1;
        for (int i = 0; i < RORTHOX_IRQ_LINES; i++)
        {
            same &= snap[i] == irq_count[i];
        }
        expect(same, "pic_irq_counts copies all 16 counters", 0, ring);
        end_case("snapshot");
    }
    printf("irq-spurious host check: %d of %d cases failed\n", total_failed, cases);
    return total_failed ? 1 : 0;
}
