#include "rorthox.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "memory.h"
#include "tap.h"

/*
 * Ring-3 probe for the syscall tests (user-pointers, command-arguments, program-arguments,
 * raw-program, elf-limit). Each mode reports on the debug log (tap.h) and ends with main's status
 * (0 if every check passed). A mode that starts a child through syscall 7 writes no results itself:
 * the child's own results (and its "# end") are the proof that it ran, and the parent's and
 * the child's lines would otherwise interleave.
 *
 *   syscheck.elf ptr        bad stack and string pointers for the syscalls that read them; ends with
 *                           "# ready syscheck" (after a long print, for the screen) and waits for a key
 *   syscheck.elf cmd<case>  syscall 7 given bad, cyclic, freed or fitting argument lists
 *   syscheck.elf get        syscall 8 into owned, read-only and unowned memory ("# ready syscheck" and a
 *                           wait for a key before and after the unowned call)
 *   syscheck.elf free...    syscall 8 into freed memory, or with a freed stack
 *   syscheck.elf badsp      syscall 8 with a bad stack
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
int bad_stack(int command, unsigned int sp);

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

/* One result: passed if <got> is an error (below 0). */
static void expect_error(const char *name, int got)
{
    char reason[48];
    if (got < 0)
    {
        tap_ok(true, name);
        return;
    }
    strcpy(reason, "got ");
    strcpy(reason + strlen(reason), itoa(got));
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
    expect("read-only memory is refused", get_arguments((void *)readonly), -2);
    tap_ok(same(readonly, before, 16), "read-only memory is unchanged");
    /* Memory the program doesn't own: syscall 8 must refuse it and write nothing. The program can't
       read it (a page fault), so the script reads its physical bytes at the two "# ready syscheck"
       markers around the call. */
    tap_ready("syscheck");
    rorthox_getkeyblock();
    expect("unowned memory is refused", get_arguments((void *)0x800000), -2);
    tap_ready("syscheck");
    rorthox_getkeyblock();
    /* Only four of eight bytes are owned: refusal must not store argc first. */
    unsigned char *tiny = malloc(4);
    if (!tiny) return no_memory();
    memset(tiny, 0x5a, 4);
    expect("four owned bytes are refused", get_arguments((void *)tiny), -2);
    int untouched = 1;
    for (int i = 0; i < 4; i++) untouched &= tiny[i] == 0x5a;
    tap_ok(untouched, "the four owned bytes are unchanged");
    tap_ok(arguments_ok(&stack, argc, argv), "arguments into the stack again");
    free(tiny); free(heap);
    return tap_done();
}

static int freed_arguments_test(const char *mode, int argc, char **argv)
{
    unsigned char *memory = malloc(8192);
    struct process_arguments stack;
    if (!memory) return no_memory();
    /* Keep the operand in the second page, away from one-block print buffers. */
    unsigned int address = (unsigned int)(memory + 4096);
    *(unsigned int *)(memory + 4096) = (unsigned int)&stack;
    free(memory);
    int freesp = !strncmp(mode, "freesp", 7);
    int rc = freesp ? bad_stack(SYSCALL_GET_PROGRAM_ARGUMENTS, address) : get_arguments((void *)address);
    expect(freesp ? "a freed stack is refused" : "a freed target is refused", rc, -2);
    tap_ok(arguments_ok(&stack, argc, argv), "arguments into the stack afterwards");
    return tap_done();
}

static struct command_argument data_node = { "child", 0 };
static const struct command_argument read_node = { "child", 0 };

static void rejected(const char *name, struct command_argument *root)
{
    expect(name, rorthox_system(root), -2);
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
        if (!strncmp(mode, "freesp", 7)) *(unsigned int *)stale = (unsigned int)&root;
        free(memory);
        int rc;
        if (!strncmp(mode, "freesp", 7)) rc = bad_stack(SYSCALL_INVOKE_SYSTEM_COMMAND, address);
        else
        {
            if (!strncmp(mode, "freenext", 9)) root.next = stale;
            rc = rorthox_system(root.next ? &root : stale);
        }
        expect("freed memory is refused", rc, -2);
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
        rejected("a NULL list", 0);
        rejected("an unowned list", (void *)0x800000);
        rejected("a list at the end of the address space", (void *)0xffffff00U);
        nodes[0].argument[0]=0; rejected("an empty program name", nodes);
        memset(nodes[0].argument,'x',sizeof(nodes[0].argument)); rejected("an unterminated program name", nodes);
        strcpy(nodes[0].argument,"syscheck.elf");
        nodes[0].next=(void *)0x800000; rejected("an unowned next node", nodes);
        nodes[0].next=&nodes[1];
        memset(nodes[1].argument,'x',sizeof(nodes[1].argument)); rejected("an unterminated argument", nodes);
        memset(nodes[1].argument,0,sizeof(nodes[1].argument));
        for(int i=0;i<RORTHOX_MAX_COMMAND_ARGUMENTS+1;i++)
        {
            if(i) strcpy(nodes[i].argument,"child");
            nodes[i].next=i<RORTHOX_MAX_COMMAND_ARGUMENTS?&nodes[i+1]:0;
        }
        rejected("a list of one node too many", nodes);
        unsigned char *short_memory=malloc(4093+sizeof(struct command_argument)-1);
        if (!short_memory) return no_memory();
        struct command_argument *short_node=(void *)(short_memory+4093);
        memset(short_node,0,sizeof(*short_node)-1); strcpy(short_node->argument,"syscheck.elf");
        rejected("a node one byte short of the page end", short_node); free(short_memory);
    }
    else if (!strncmp(mode,"self",5) || !strncmp(mode,"two",4))
    {
        nodes[0].next = mode[0]=='s'?nodes:&nodes[1];
        strcpy(nodes[1].argument,"child"); nodes[1].next=nodes;
        rejected(mode[0]=='s' ? "a list that points to itself" : "a list of two nodes in a cycle", nodes);
    }
    else
    {
        expect("a bad stack is refused", bad_stack(SYSCALL_INVOKE_SYSTEM_COMMAND,0xfffffffeU), -2);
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

/* Syscalls 0, 1, 3, 4, 5, 6, 10, 11, 12, 13-18, 26 and 27 read their stack arguments through a
   checked copy, and 1, 6, 10 and 26 their string too: a freed stack, and freed, unowned and
   unterminated-at-the-end string pointers give an error instead of a kernel fault or an
   overread. */
static int pointer_test(void)
{
    char *freed = malloc(4096);
    char *end = malloc(4096);
    if (!freed || !end) return no_memory();
    strcpy(freed, "syscheck: stale\n");
    free(freed);
    /* ESP in the freed page (supervisor-only now): every syscall must refuse its arguments.
       malloc and load return 0 on any error. */
    unsigned int sp = (unsigned int)freed + 64;
    expect("freed stack: syscall 0 (sum)", bad_stack(SYSCALL_SUM, sp), -2);
    expect("freed stack: syscall 3 (putchar)", bad_stack(SYSCALL_PUTCHAR, sp), -2);
    expect("freed stack: syscall 1 (print)", bad_stack(SYSCALL_PRINT, sp), -2);
    expect("freed stack: syscall 10 (printc)", bad_stack(SYSCALL_PRINTC, sp), -2);
    expect("freed stack: syscall 5 (free)", bad_stack(SYSCALL_FREE, sp), -2);
    expect("freed stack: syscall 4 (malloc) returns 0", bad_stack(SYSCALL_MALLOC, sp), 0);
    expect("freed stack: syscall 6 (load) returns 0", bad_stack(SYSCALL_PROCESS_LOAD_START, sp), 0);
    expect("freed stack: syscall 11 (move cursor)", bad_stack(SYSCALL_TERMINAL_MOVE_CURSOR, sp), -2);
    expect("freed stack: syscall 12 (sleep)", bad_stack(SYSCALL_SLEEP, sp), -2);
    expect("freed stack: syscall 13 (open)", bad_stack(SYSCALL_FILE_OPEN, sp), -2);
    expect("freed stack: syscall 14 (read)", bad_stack(SYSCALL_FILE_READ, sp), -2);
    expect("freed stack: syscall 15 (write)", bad_stack(SYSCALL_FILE_WRITE, sp), -2);
    expect("freed stack: syscall 16 (seek)", bad_stack(SYSCALL_FILE_SEEK, sp), -2);
    expect("freed stack: syscall 17 (stat)", bad_stack(SYSCALL_FILE_STAT, sp), -2);
    expect("freed stack: syscall 18 (close)", bad_stack(SYSCALL_FILE_CLOSE, sp), -2);
    expect("freed stack: syscall 26 (debug write)", bad_stack(SYSCALL_DEBUG_WRITE, sp), -2);
    expect("freed stack: syscall 27 (debug exit)", bad_stack(SYSCALL_DEBUG_EXIT, sp), -2);
    /* Numbers past the table, negative ones included, run nothing and return 0 (the stack is
       owned, so only the number can be refused). */
    unsigned int owned = (unsigned int)&sp;
    expect("unknown syscall SYSCALL_COUNT returns 0", bad_stack(SYSCALL_COUNT, owned), 0);
    expect("unknown syscall 0x3ff returns 0", bad_stack(0x3ff, owned), 0);
    expect("unknown syscall 0x80000000 returns 0", bad_stack((int)0x80000000U, owned), 0);
    expect("unknown syscall 0xffffffff returns 0", bad_stack((int)0xffffffffU, owned), 0);
    expect_error("freed string: syscall 1 (print)", print_result(freed));
    expect_error("unowned string: syscall 1 (print)", print_result((void *)0x800000));
    expect_error("unowned string: syscall 10 (printc)", printc_result((void *)0x800000, 2));
    /* Load returns 0 on every error, so this only shows that a freed path doesn't fault. */
    expect("freed string: syscall 6 (load) returns 0", load_result(freed), 0);
    expect_error("freed string: syscall 26 (debug write)", rorthox_debug_write(freed));
    expect_error("unowned string: syscall 26 (debug write)", rorthox_debug_write((void *)0x800000));
    memset(end, 'A', 4096);
    /* Nothing the program owns follows end: it was allocated after freed and is freed last. */
    expect_error("unterminated string: syscall 1 (print)", print_result(end + 4096 - 8));
    expect_error("unterminated string: syscall 26 (debug write)", rorthox_debug_write(end + 4096 - 8));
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
    if (!strncmp(argv[1], "free", 4)) return freed_arguments_test(argv[1], argc, argv);
    if (!strncmp(argv[1], "get", 4)) return arguments_test(argc, argv);
    if (!strncmp(argv[1], "ptr", 4)) return pointer_test();
    if (!strncmp(argv[1], "badsp", 6))
    {
        expect("syscall 8 with a bad stack is refused", bad_stack(SYSCALL_GET_PROGRAM_ARGUMENTS, 0xfffffffeU), -2);
        expect("syscall 8 into the end of the address space is refused", get_arguments((void *)0xfffffffcU), -2);
        return tap_done();
    }
    /* syscheck.elf <file>: a file that starts; it writes the results. */
    struct command_argument *node = malloc(sizeof(*node));
    if (!node) return 1;
    memset(node, 0, sizeof(*node));
    strcpy(node->argument, argv[1]);
    rorthox_system(node);
    free(node);
    return 0;
}
