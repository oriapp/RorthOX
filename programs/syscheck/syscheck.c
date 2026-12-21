#include "rorthox.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "tap.h"
#include "../filetest/rawcall.h"

/*
 * Ring-3 probe for the syscall tests (user-pointers, command-arguments, program-arguments,
 * raw-program, elf-limit, syscall-registers). Each mode reports on the debug log (tap.h) and ends with
 * main's status (0 if every check passed). A mode that starts a child through syscall 7 writes no
 * results itself: the child's own results (and its "# end") are the proof that it ran, and the
 * parent's and the child's lines would otherwise interleave.
 *
 *   syscheck.elf ptr        bad string pointers for the syscalls that read them; ends with
 *                           "# ready syscheck" (after a long print, for the screen) and waits for a key
 *   syscheck.elf cmd<case>  syscall 7 given bad, cyclic, freed or fitting argument lists
 *   syscheck.elf get        syscall 8 into owned, read-only and unowned memory ("# ready syscheck" and a
 *                           wait for a key before and after the unowned call)
 *   syscheck.elf freeget    syscall 8 into freed memory
 *   syscheck.elf regs       the register ABI: arguments in ebx..ebp, every register but eax kept, a bad
 *                           esp or null data selectors harmless; ends by starting blank.elf through 7
 *   syscheck.elf <file> <n> syscall 7 starting <file>, which must return <n>
 *   syscheck.elf <file>     syscall 7 starting <file>, which must start (it writes its own results)
 *   syscheck.elf            (and "child" arguments) a child: checks its own arguments
 */

/* Observe EAX without changing the public void wrapper. */
int get_arguments(struct process_arguments *) __asm__("rorthox_process_get_arguments");
/* Observe EAX of the string syscalls (1, 6, 10) through the same wrappers. */
int print_result(const char *) __asm__("print");
int printc_result(const char *, int) __asm__("printc");
int load_result(const char *) __asm__("rorthox_process_load_start");

static struct process_arguments writable = {123, (void *)456};
static struct process_arguments zeroed;
static const unsigned char readonly[16] = "do not overwrite";
/* Memory no program owns and the kernel never uses: below its fixed area's top, outside the kernel image and
   stacks. Kernel heap frames, even ones nobody has taken yet, can become a program's memory. */
#define UNOWNED ((void *)0x300000)

/* One result: passed if <got> is <want>, else failed with both values. */
static void expect(const char *name, int got, int want)
{
    char reason[48];
    if (got == want)
    {
        tap_ok(true, name);
        return;
    }
    strcpy(reason, "got ");
    strcpy(reason + strlen(reason), itoa(got));
    strcpy(reason + strlen(reason), " want ");
    strcpy(reason + strlen(reason), itoa(want));
    tap_fail(name, reason);
}

static int no_memory(void)
{
    tap_fail("allocate memory", "malloc failed");
    return tap_done();
}

static int same(const volatile unsigned char *a, const unsigned char *b, int n)
{
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static int arguments_ok(struct process_arguments *p, int argc, char **argv)
{
    return get_arguments(p) == 0 && p->argc == argc && p->argv == argv;
}
static int arguments_test(int argc, char **argv)
{
    struct process_arguments stack;
    unsigned char *heap = malloc(8192);
    if (!heap) return no_memory();
    tap_ok(arguments_ok(&stack, argc, argv), "arguments into the stack");
    tap_ok(arguments_ok((void *)(heap + 3), argc, argv), "arguments into an unaligned heap address");
    tap_ok(arguments_ok((void *)(heap + 4093), argc, argv), "arguments across a page edge");
    tap_ok(arguments_ok(&writable, argc, argv), "arguments into a global with data");
    tap_ok(arguments_ok(&zeroed, argc, argv), "arguments into a zeroed global");
    unsigned char before[16];
    for (int i = 0; i < 16; i++) before[i] = ((volatile unsigned char *)readonly)[i];
    expect("read-only memory is refused", get_arguments((void *)readonly), -EFAULT);
    tap_ok(same(readonly, before, 16), "read-only memory is unchanged");
    /* Memory the program doesn't own: syscall 8 must refuse it and write nothing. The program can't
       read it (a page fault), so the script reads its physical bytes (at 3 MiB, which the kernel
       never uses) at the two "# ready syscheck" markers around the call. */
    tap_ready("syscheck");
    rorthox_getkeyblock();
    expect("unowned memory is refused", get_arguments(UNOWNED), -EFAULT);
    tap_ready("syscheck");
    rorthox_getkeyblock();
    /* Only four of eight bytes are owned: refusal must not store argc first. */
    unsigned char *tiny = malloc(4);
    if (!tiny) return no_memory();
    memset(tiny, 0x5a, 4);
    expect("four owned bytes are refused", get_arguments((void *)tiny), -EFAULT);
    int untouched = 1;
    for (int i = 0; i < 4; i++) untouched &= tiny[i] == 0x5a;
    tap_ok(untouched, "the four owned bytes are unchanged");
    expect("syscall 8 into the end of the address space is refused", get_arguments((void *)0xfffffffcU), -EFAULT);
    tap_ok(arguments_ok(&stack, argc, argv), "arguments into the stack again");
    free(tiny); free(heap);
    return tap_done();
}

static int freed_arguments_test(int argc, char **argv)
{
    unsigned char *memory = malloc(8192);
    struct process_arguments stack;
    if (!memory) return no_memory();
    /* Keep the target in the second page, away from one-block print buffers. */
    unsigned int address = (unsigned int)(memory + 4096);
    free(memory);
    expect("a freed target is refused", get_arguments((void *)address), -EFAULT);
    tap_ok(arguments_ok(&stack, argc, argv), "arguments into the stack afterwards");
    return tap_done();
}

static struct command_argument data_node = { "child", 0 };
static const struct command_argument read_node = { "child", 0 };

static void rejected(const char *name, struct command_argument *root, int want)
{
    expect(name, rorthox_system(root), want);
}

/* The cases of syscall 7 that must be refused: results and the plan are written here. */
static int command_refused(const char *mode)
{
    if (!strncmp(mode, "free", 4))
    {
        unsigned char *memory = malloc(8192);
        struct command_argument root = { "syscheck.elf", 0 };
        /* A live block after these two pages keeps the snapshot from reusing them. */
        void *guard = malloc(4096);
        if (!memory || !guard) return no_memory();
        unsigned int address = (unsigned int)(memory + 4096);
        struct command_argument *stale = (void *)address;
        memset(stale, 0, sizeof(*stale));
        strcpy(stale->argument, !strncmp(mode, "freenext", 9) ? "child" : "syscheck.elf");
        free(memory);
        if (!strncmp(mode, "freenext", 9)) root.next = stale;
        int rc = rorthox_system(root.next ? &root : stale);
        expect("freed memory is refused", rc, -EFAULT);
        free(guard);
        return tap_done();
    }
    unsigned char *memory = malloc((RORTHOX_MAX_COMMAND_ARGUMENTS+1)*sizeof(struct command_argument)+8192);
    if (!memory) return no_memory();
    struct command_argument *nodes = (void *)memory;
    memset(memory, 0, (RORTHOX_MAX_COMMAND_ARGUMENTS+1)*sizeof(*nodes)+8192);
    strcpy(nodes[0].argument, "syscheck.elf");
    if (!strncmp(mode,"bad",4))
    {
        rejected("a NULL list", 0, -EFAULT);
        rejected("an unowned list", UNOWNED, -EFAULT);
        rejected("a list at the end of the address space", (void *)0xffffff00U, -EFAULT);
        nodes[0].argument[0] = 0;
        rejected("an empty program name", nodes, -EINVARG);
        memset(nodes[0].argument, 'x', sizeof(nodes[0].argument));
        rejected("an unterminated program name", nodes, -EINVARG);
        strcpy(nodes[0].argument,"syscheck.elf");
        nodes[0].next = UNOWNED;
        rejected("an unowned next node", nodes, -EFAULT);
        nodes[0].next=&nodes[1];
        memset(nodes[1].argument, 'x', sizeof(nodes[1].argument));
        rejected("an unterminated argument", nodes, -EINVARG);
        memset(nodes[1].argument,0,sizeof(nodes[1].argument));
        for(int i=0;i<RORTHOX_MAX_COMMAND_ARGUMENTS+1;i++)
        {
            if(i) strcpy(nodes[i].argument,"child");
            nodes[i].next=i<RORTHOX_MAX_COMMAND_ARGUMENTS?&nodes[i+1]:0;
        }
        rejected("a list of one node too many", nodes, -EINVARG);
        unsigned char *short_memory=malloc(4093+sizeof(struct command_argument)-1);
        if (!short_memory) return no_memory();
        struct command_argument *short_node=(void *)(short_memory+4093);
        memset(short_node,0,sizeof(*short_node)-1); strcpy(short_node->argument,"syscheck.elf");
        rejected("a node one byte short of the page end", short_node, -EFAULT);
        free(short_memory);
    }
    else if (!strncmp(mode,"self",5) || !strncmp(mode,"two",4))
    {
        nodes[0].next = mode[0]=='s'?nodes:&nodes[1];
        strcpy(nodes[1].argument,"child"); nodes[1].next=nodes;
        rejected(mode[0] == 's' ? "a list that points to itself" : "a list of two nodes in a cycle", nodes, -EINVARG);
    }
    else
    {
        tap_fail(mode, "unknown mode");
    }
    free(memory);
    return tap_done();
}

/* The cases of syscall 7 that start a child (it writes the results). */
static void command_child(const char *mode)
{
    unsigned char *memory = malloc((RORTHOX_MAX_COMMAND_ARGUMENTS+1)*sizeof(struct command_argument)+8192);
    if (!memory) return;
    struct command_argument *nodes = (void *)memory;
    memset(memory, 0, (RORTHOX_MAX_COMMAND_ARGUMENTS+1)*sizeof(*nodes)+8192);
    strcpy(nodes[0].argument, "syscheck.elf");
    struct command_argument stack_node={"child",0};
    struct command_argument *root=nodes;
    if(!strncmp(mode,"mixed",6)) { nodes[0].next=&stack_node; stack_node.next=&data_node; }
    if(!strncmp(mode,"readnode",9)) nodes[0].next=(void *)&read_node;
    if(!strncmp(mode,"max",4))
    {
        for(int i=1;i<RORTHOX_MAX_COMMAND_ARGUMENTS;i++) strcpy(nodes[i].argument,i==RORTHOX_MAX_COMMAND_ARGUMENTS-1?"last":"child");
        for(int i=0;i<RORTHOX_MAX_COMMAND_ARGUMENTS-1;i++) nodes[i].next=&nodes[i+1];
    }
    if(!strncmp(mode,"boundary",9))
    {
        root=(void *)(memory+4093); memset(root,0,sizeof(*root)); strcpy(root->argument,"syscheck.elf");
        root->next=&nodes[1];
        memset(nodes[1].argument,'x',sizeof(nodes[1].argument));
        nodes[1].argument[sizeof(nodes[1].argument)-1]=0;
    }
    rorthox_system(root);
    free(memory);
}

/* Syscalls 1, 6, 10 and 26 read their string through a checked copy: freed, unowned and
   unterminated-at-the-end string pointers give an error instead of a kernel fault or an
   overread. */
static int pointer_test(void)
{
    char *freed = malloc(4096);
    char *end = malloc(4096);
    if (!freed || !end) return no_memory();
    strcpy(freed, "syscheck: stale\n");
    free(freed);
    expect("freed string: syscall 1 (print)", print_result(freed), -EFAULT);
    expect("unowned string: syscall 1 (print)", print_result(UNOWNED), -EFAULT);
    expect("unowned string: syscall 10 (printc)", printc_result(UNOWNED, 2), -EFAULT);
    expect("NULL string: syscall 1 (print)", print_result(0), -EFAULT);
    expect("NULL string: syscall 10 (printc)", printc_result(0, 2), -EFAULT);
    /* Load returns 0 on every error, so this only shows that a freed path doesn't fault. */
    expect("freed string: syscall 6 (load) returns 0", load_result(freed), 0);
    expect("freed string: syscall 26 (debug write)", rorthox_debug_write(freed), -EFAULT);
    expect("unowned string: syscall 26 (debug write)", rorthox_debug_write(UNOWNED), -EFAULT);
    memset(end, 'A', 4096);
    /* Nothing the program owns follows end: it was allocated after freed and is freed last. */
    expect("unterminated string: syscall 1 (print)", print_result(end + 4096 - 8), -EFAULT);
    expect("unterminated string: syscall 26 (debug write)", rorthox_debug_write(end + 4096 - 8), -EFAULT);
    expect("a valid string still prints", print_result("syscheck: valid print\n"), 0);
    free(end);
    /* 1100 bytes that cross a page edge: print copies at most 1023 of them, so the screen
       shows "...TRUN|" and never the X. This is last: the script reads the screen at "# ready". */
    char *two = malloc(8192);
    if (!two) return no_memory();
    char *s = two + 4096 - 600;
    memset(s, '-', 1100);
    memcpy(s + 1019, "TRUNX", 5);
    s[1100] = 0;
    expect("a string of 1100 bytes is printed (cut)", print_result(s), 0);
    print("|\n");
    tap_ready("syscheck");
    rorthox_getkeyblock();
    free(two);
    return tap_done();
}

/* The number in "-2" or "5". */
static int number(const char *text)
{
    int sign = 1, value = 0;
    if (*text == '-') { sign = -1; text++; }
    for (; *text >= '0' && *text <= '9'; text++) value = value * 10 + (*text - '0');
    return sign * value;
}

/* syscheck.elf regs: syscall arguments in registers. Every call goes through raw_syscall, so the
   test picks every register: arguments in ebx, ecx, edx, esi, edi, ebp, the rest garbage, and esp
   anywhere, since the kernel never reads the user stack. */
static uint32_t regs_stack[64]; /* an owned stack for the calls that need a good one */
#define GOOD_ESP ((uint32_t)&regs_stack[64])

/* Every register but eax comes back as it went in. */
static int kept(const struct raw_call *in, const struct raw_call *out)
{
    return out->ebx == in->ebx && out->ecx == in->ecx && out->edx == in->edx && out->esi == in->esi &&
           out->edi == in->edi && out->ebp == in->ebp && out->esp == in->esp;
}

/* One call of *in with its esp; *out gets what the registers held afterwards. Returns eax. */
static int raw_run(const struct raw_call *in, struct raw_call *out)
{
    *out = *in;
    out->flags |= RAW_CALL_ESP;
    return raw_syscall(out);
}

/* A call that must return want and keep every other register. */
static void expect_kept(const char *name, const struct raw_call *in, int want)
{
    struct raw_call out;
    int got = raw_run(in, &out);
    if (!kept(in, &out))
    {
        tap_fail(name, "a register other than eax changed");
        return;
    }
    expect(name, got, want);
}

static uint32_t seed = 0x5eed2026;
static uint32_t next_random(void)
{
    seed = seed * 1664525U + 1013904223U;
    return seed;
}

static int registers_test(int argc, char **argv)
{
    unsigned char *memory = malloc(8192);
    if (!memory) return no_memory();
    free(memory);
    /* An esp in the second page of a freed allocation (not present now), and one at the very top. */
    const uint32_t freed_esp = (uint32_t)memory + 4096 + 64, top_esp = 0xfffffff0U;

    struct raw_call sum = { .eax = SYSCALL_SUM, .ebx = 2, .ecx = 3, .edx = 0x11111111U,
                            .esi = 0x22222222U, .edi = 0x33333333U, .ebp = 0x44444444U, .esp = GOOD_ESP };
    struct raw_call out;
    int got = raw_run(&sum, &out);
    expect("sum(2, 3) in ebx and ecx returns 5", got, 5);
    tap_ok(kept(&sum, &out), "sum keeps ebx, ecx, edx, esi, edi, ebp and esp");
    sum.esp = freed_esp;
    expect_kept("sum with esp in a freed page", &sum, 5);
    sum.esp = top_esp;
    expect_kept("sum with esp 0xfffffff0", &sum, 5);
    sum.esp = GOOD_ESP;
    sum.flags = RAW_CALL_NULL_SEGMENTS;
    got = raw_run(&sum, &out);
    expect("sum with null ds, es, fs and gs returns 5", got, 5);
    tap_ok(kept(&sum, &out) && out.ds == USER_DATA_SEGMENT && out.es == USER_DATA_SEGMENT &&
           out.fs == USER_DATA_SEGMENT && out.gs == USER_DATA_SEGMENT,
           "null selectors come back as the user data selector");

    struct raw_call garbage = { .ebx = 0xdeadbeefU, .ecx = 0x800000U, .edx = 0xffffffffU, .esi = 0x100000U,
                                .edi = 0x80000000U, .ebp = 0xfffffffcU, .esp = freed_esp };
    garbage.eax = SYSCALL_GET_TICKS;
    uint32_t before = rorthox_get_ticks();
    got = raw_run(&garbage, &out);
    uint32_t after = rorthox_get_ticks();
    tap_ok(kept(&garbage, &out) && (uint32_t)got - before <= after - before,
           "get_ticks with garbage in every argument register");
    garbage.eax = SYSCALL_GETKEY;
    expect_kept("getkey with garbage in every argument register gives no key", &garbage, 0);

    /* A seeded run of sums with random registers and a random esp. */
    int first = -1;
    for (int i = 0; i < 500; i++)
    {
        int a = (int)(next_random() >> 2) - 0x20000000, b = (int)(next_random() >> 2) - 0x20000000;
        struct raw_call in = { .eax = SYSCALL_SUM, .ebx = (uint32_t)a, .ecx = (uint32_t)b,
                               .edx = next_random(), .esi = next_random(), .edi = next_random(),
                               .ebp = next_random(), .esp = next_random() };
        if (first < 0 && (raw_run(&in, &out) != a + b || !kept(&in, &out)))
        {
            first = i;
        }
    }
    expect("500 seeded sums with random registers and esp (first failure)", first, -1);

    /* A bad pointer in each argument position reaches that argument's check, and nothing changes. */
    struct raw_call bad = {.eax = SYSCALL_PRINT, .ebx = (uint32_t)UNOWNED, .ecx = 0x55555555U, .edx = 0x66666666U, .esi = 0x77777777U, .edi = 0x88888888U, .ebp = 0x99999999U, .esp = GOOD_ESP};
    expect_kept("print with an unowned pointer in ebx", &bad, -EFAULT);
    bad.eax = SYSCALL_RENAME;
    bad.ebx = (uint32_t)"0:/blank.elf";
    bad.ecx = 0x100000U;
    expect_kept("rename with 0x100000 in ecx", &bad, -EFAULT);
    int fd = rorthox_open("0:/blank.elf", RORTHOX_FILE_READ);
    tap_ok(fd > 0, "the old name still opens");
    if (fd > 0) rorthox_close(fd);
    bad.eax = SYSCALL_READDIR;
    bad.ebx = (uint32_t)"0:/";
    bad.ecx = 0;
    bad.edx = 0xfffffffcU;
    expect_kept("readdir with 0xfffffffc in edx", &bad, -EFAULT);
    unsigned char copy[16];
    for (int i = 0; i < 16; i++) copy[i] = ((volatile unsigned char *)readonly)[i];
    bad.edx = (uint32_t)readonly;
    expect_kept("readdir into read-only memory in edx", &bad, -EFAULT);
    tap_ok(same(readonly, copy, 16), "the read-only memory is unchanged");
    uint32_t cursor = 0;
    bad.eax = SYSCALL_KLOG_READ;
    bad.ebx = (uint32_t)&cursor;
    bad.ecx = 0x100000U;
    bad.edx = 64;
    expect_kept("klog_read with 0x100000 in ecx", &bad, -EFAULT);
    expect("the klog cursor is unchanged", (int)cursor, 0);

    /* Syscall 8 with esp in a freed page writes argc and argv to the struct in ebx. */
    struct process_arguments arguments = { 0, 0 };
    struct raw_call get = { .eax = SYSCALL_GET_PROGRAM_ARGUMENTS, .ebx = (uint32_t)&arguments,
                            .ecx = 0xdead0001U, .edx = 0xdead0002U, .esp = freed_esp };
    expect_kept("syscall 8 with esp in a freed page", &get, 0);
    tap_ok(arguments.argc == argc && arguments.argv == argv, "syscall 8 wrote argc and argv");

    /* Numbers past the table, negative ones included, run nothing and return -ENOSYS. */
    static const uint32_t unknown[] = { SYSCALL_COUNT, 0x3ff, 0x80000000U, 0xffffffffU };
    static const char *const unknown_names[] = { "unknown syscall SYSCALL_COUNT returns -ENOSYS",
        "unknown syscall 0x3ff returns -ENOSYS", "unknown syscall 0x80000000 returns -ENOSYS",
        "unknown syscall 0xffffffff returns -ENOSYS" };
    for (int i = 0; i < 4; i++)
    {
        garbage.eax = unknown[i];
        expect_kept(unknown_names[i], &garbage, -ENOSYS);
    }

    /* The calls that come back through task_return: a sleep (argument in ebx) and syscall 7,
       whose caller resumes with eax = 7 once blank.elf has started. */
    struct raw_call nap = { .eax = SYSCALL_SLEEP, .ebx = 10, .ecx = 0x12345678U, .edx = 0x23456789U,
                            .esi = 0x3456789aU, .edi = 0x456789abU, .ebp = 0x56789abcU, .esp = top_esp };
    expect_kept("sleep(10) in ebx", &nap, 0);
    struct command_argument *node = malloc(sizeof(*node));
    if (!node) return no_memory();
    memset(node, 0, sizeof(*node));
    strcpy(node->argument, "blank.elf");
    struct raw_call system = { .eax = SYSCALL_INVOKE_SYSTEM_COMMAND, .ebx = (uint32_t)node,
                               .ecx = 0xcafe0001U, .edx = 0xcafe0002U, .esi = 0xcafe0003U,
                               .edi = 0xcafe0004U, .ebp = 0xcafe0005U, .esp = GOOD_ESP };
    expect_kept("syscall 7 starting blank.elf", &system, SYSCALL_INVOKE_SYSTEM_COMMAND);
    free(node);
    return tap_done();
}

int main(int argc, char **argv)
{
    if (argc == 1 || (argc >= 2 && (!strncmp(argv[1],"child",6) || argv[1][0]=='x')))
    {
        int good=argc==1 || (argc==2 && (!strncmp(argv[1],"child",6) || strlen(argv[1])==RORTHOX_COMMAND_ARGUMENT_SIZE-1)) ||
            (argc==3 && !strncmp(argv[2],"child",6)) ||
            (argc==RORTHOX_MAX_COMMAND_ARGUMENTS && !strncmp(argv[argc-1],"last",5));
        good &= !strncmp(argv[0],"syscheck.elf",13);
        tap_ok(good, "the child got its arguments");
        return tap_done();
    }
    if (argc == 3)
    {
        /* syscheck.elf <file> <result>: a file syscall 7 must refuse. */
        struct command_argument *node = malloc(sizeof(*node));
        if (!node) return no_memory();
        memset(node, 0, sizeof(*node));
        strcpy(node->argument, argv[1]);
        expect("syscall 7 refuses the file", rorthox_system(node), number(argv[2]));
        free(node);
        return tap_done();
    }
    if (argc != 2) return 1;
    if (!strncmp(argv[1],"cmd",3))
    {
        const char *mode = argv[1] + 3;
        /* These start a child, the rest are refused. */
        if (!strncmp(mode,"one",4) || !strncmp(mode,"mixed",6) || !strncmp(mode,"readnode",9) ||
            !strncmp(mode,"max",4) || !strncmp(mode,"boundary",9))
        {
            command_child(mode);
            return 0;
        }
        return command_refused(mode);
    }
    if (!strncmp(argv[1], "freeget", 8)) return freed_arguments_test(argc, argv);
    if (!strncmp(argv[1], "get", 4)) return arguments_test(argc, argv);
    if (!strncmp(argv[1], "ptr", 4)) return pointer_test();
    if (!strncmp(argv[1], "regs", 5)) return registers_test(argc, argv);
    /* syscheck.elf <file>: a file that starts; it writes the results. */
    struct command_argument *node = malloc(sizeof(*node));
    if (!node) return 1;
    memset(node, 0, sizeof(*node));
    strcpy(node->argument, argv[1]);
    rorthox_system(node);
    free(node);
    return 0;
}
