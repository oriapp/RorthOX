/* Real syscall 8, region ownership and copies; noncontiguous backing and atomic refusal. */
#include "host.h"
#include "kalloc.h"
#include "process-host.h"
#include "config.h"
#include "status.h"
#include "memory/memory.h"
#include "memory/paging/paging.h"
#include "task/process.h"
#include "isr80h/syscall.h"
#include "loader/formats/elfloader.h"
extern int process_user_span(struct process *, user_addr_t, int, uint32_t *) __attribute__((weak));
extern int task_copy_to_user(struct task *, struct user_ptr, const void *, uint32_t) __attribute__((weak));
extern int task_copy_from_user(struct task *, void *, struct user_ptr, uint32_t) __attribute__((weak));
unsigned int alarm(unsigned int);
static unsigned char blank[PROGRAM_FILE_ROOM];
static int blank_size;
static int span(struct process *p, uint32_t a, int w, int expected, uint32_t length)
{
    uint32_t n = 0;
    int rc = process_user_span(p, a, w, &n);
    if (rc != expected || (!rc && n != length))
    { printf("span %x write=%d: rc=%d length=%u want=%d/%u\n", a,w,rc,n,expected,length); return 1; }
    return 0;
}
static int one(int mode)
{
    kalloc_init(); kalloc_set_alignment(4096); host_reset(); host_file_serve(blank, blank_size);
    struct process *p = host_load_caller();
    p->arguments.argc = 17;
    p->arguments.argv = 0x123456;
    uint32_t *operand = process_malloc(p, 4);
    /* A readable but unowned target must remain untouched. */
    if (mode == 0)
    {
        unsigned char *outside = kzalloc(32); memset(outside, 0x5a, 32);
        int rc = (int)HOST_SYSCALL(get_program_arguments, (unsigned long)(outside+3));
        int changed = 0; for (int i=0;i<32;i++) changed |= outside[i] != 0x5a;
        printf("unowned target: result=%d changed=%d\n",rc,changed);
        return rc != -EFAULT || changed;
    }
    if (!process_user_span || !task_copy_to_user || !task_copy_from_user)
    { printf("copy/ownership API absent (separate from behavioural case 0)\n"); return 1; }
    if (mode == 1)
    {
        int bad=0; uint32_t bottom=RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_END;
        bad |= span(p,bottom,1,0,USER_PROGRAM_STACK_SIZE);
        bad |= span(p,bottom+USER_PROGRAM_STACK_SIZE-1,1,0,1);
        bad |= span(p,bottom-1,0,-EINVARG,0);
        bad |= span(p,bottom+USER_PROGRAM_STACK_SIZE,0,-EINVARG,0);
        unsigned char *mem=process_malloc(p,19); uint32_t a=(uint32_t)(unsigned long)mem;
        bad |= span(p,a+3,1,0,16); bad |= span(p,a+19,0,-EINVARG,0);
        bad |= span(p,a-1,0,-EINVARG,0);
        process_free(p, virt_to_phys(mem));
        bad |= span(p, a, 0, -EINVARG, 0);
        bad |= span(p,(uint32_t)(unsigned long)p->stack,0,-EINVARG,0);
        bad |= span(p, (uint32_t)(unsigned long)p->elf_file->header, 0, -EINVARG, 0);
        for (unsigned int i = 0; i < p->elf_file->segment_count; i++)
        {
            struct elf32_phdr *ph = elf_program_header(p->elf_file, i);
            if(ph->p_type!=PT_LOAD || !ph->p_memsz) continue;
            bad |= span(p,ph->p_vaddr,0,0,ph->p_memsz);
            bad |= span(p,ph->p_vaddr,1,ph->p_flags&PF_W?0:-EINVARG,ph->p_memsz);
            /* Segment padding, unlike adjacent exact regions, is not owned. */
            if ((ph->p_vaddr+ph->p_memsz)&4095) bad |= span(p,ph->p_vaddr+ph->p_memsz,0,-EINVARG,0);
        }
        struct process *foreign=0;
        if(process_load("0:/foreign.elf",&foreign,RORTHOX_PLEDGE_ALL)!=0) return 1;
        void *foreign_memory=process_malloc(foreign,16);
        if(!foreign_memory) return 1;
        bad |= span(p,(uint32_t)(unsigned long)foreign_memory,0,-EINVARG,0);
        bad |= task_copy_to_user(p->task,user_ptr_from_word((unsigned long)operand),0,0)!=-EINVARG;
        p->filetype=PROCESS_FILETYPE_BINARY; p->size=13;
        bad |= span(p,RORTHOX_PROGRAM_VIRTUAL_ADDRESS+12,1,0,1);
        bad |= span(p,RORTHOX_PROGRAM_VIRTUAL_ADDRESS+13,0,-EINVARG,0);
        bad |= span(p,0,0,-EINVARG,0);
        return bad;
    }
    const uint32_t base=0x20000000;
    kalloc_guard_next(4096,KALLOC_GUARD_ABOVE); unsigned char *a=kzalloc(4096);
    kalloc_guard_next(4096,KALLOC_GUARD_ABOVE); unsigned char *b=kzalloc(4096);
    memset(a,0x5a,4096); memset(b,0x5a,4096);
    p->allocations[10].ptr=(void *)(unsigned long)base; p->allocations[10].size=8192;
    paging_map(p->task->page_directory,(void *)(unsigned long)base,a,7);
    paging_map(p->task->page_directory,(void *)(unsigned long)(base+4096),b, mode==3 || mode==12?5:mode==4 || mode==13?2:7);
    user_addr_t target = base + 4092;
    if(mode==5) p->allocations[10].size=4096; /* second half unowned */
    if(mode==6) { p->allocations[10].size=4096; p->allocations[11].ptr=(void *)(unsigned long)(base+4096); p->allocations[11].size=4096; }
    if(mode==7) { p->allocations[10].size=4096; p->allocations[11].ptr=(void *)(unsigned long)(base+4097); p->allocations[11].size=4095; }
    if(mode==8)
    {
        target = (user_addr_t)-4; /* wraps at the top of a user address */
        p->allocations[10].ptr = (void *)(target & ~(user_addr_t)4095);
        p->allocations[10].size = 4096;
        paging_map(p->task->page_directory, p->allocations[10].ptr, a, 7);
    }
    if(mode==14)
    {
        /* The ownership boundary is inside one mapped page, not at its end. */
        target=base+128;
        p->allocations[10].ptr=(void *)(unsigned long)target;
        p->allocations[10].size=4;
    }
    if(mode==9) target=0;
    if(mode==10) { static struct process foreign; process_switch(&foreign); }
    if(mode==12 || mode==13)
    {
        unsigned char result[8]; memset(result,0x33,sizeof(result));
        int rc=task_copy_from_user(p->task,result,user_ptr_from_word(target),sizeof(result));
        int bad = rc != (mode == 12 ? 0 : -EFAULT);
        for(int i=0;i<8;i++) bad |= result[i]!=(mode==12?0x5a:0x33);
        return bad;
    }
    struct host_snapshot before,after; char msg[200]; host_reset();
    host_snapshot_take(&before,msg,sizeof(msg));
    int calls=kalloc_calls();
    extern int host_translate_calls;
    host_translate_calls=0;
    int rc=(int)HOST_SYSCALL(get_program_arguments, target);
    host_snapshot_take(&after,msg,sizeof(msg));
    int good=mode==2 || mode==6 || mode==10;
    unsigned char expected[sizeof(struct process_arguments)];
    struct process_arguments result = {17, 0x123456};
    memcpy(expected, &result, sizeof(result));
    int bad = rc != (good ? 0 : -EFAULT) || host_snapshot_compare(&before, &after, msg, sizeof(msg));
    for(int i=0;i<4096;i++)
    {
        unsigned char va=good && i>=4092?expected[i-4092]:0x5a;
        unsigned char vb=good && i<(int)sizeof(result)-4?expected[i+4]:0x5a;
        /* LP64 inserts padding after argc; the guest has no such bytes. */
        int padding = good && i < (int)__builtin_offsetof(struct process_arguments, argv)-4;
        if(a[i]!=va || (!padding && b[i]!=vb)) bad=1;
    }
    if(kalloc_calls()!=calls || host_map_calls) { printf("copy allocated or changed mappings\n"); bad=1; }
    /* A wrapped target is refused before any page of it is translated. */
    if(mode==8 && host_translate_calls!=0) { printf("wrapped target was translated\n"); bad=1; }
    if(host_switch_count) { printf("copy switched address spaces\n"); bad=1; }
    printf("destination case %d result=%d good=%d failed=%d\n",mode,rc,good,bad);
    return bad;
}
int main(int argc,char **argv)
{
    int fd=argc==2?open(argv[1],O_RDONLY):-1;
    blank_size=fd<0?-1:read(fd,blank,sizeof(blank)); if(blank_size<52) return 2; close(fd);
    int failures=0, cases=0;
    for(int i=0;i<15;i++)
    {
        if(i==11) continue; /* case 11 was an unreadable operand: arguments are no longer read here */
        cases++;
        fflush(0); int pid=fork(); if(!pid) {alarm(3);int rc=one(i);fflush(0);_exit(rc);}
        int status;waitpid(pid,&status,0);
        if(!WIFEXITED(status)||WEXITSTATUS(status)) {printf("FAIL program-arguments case %d status=%d\n",i,status);failures++;}
    }
    printf("program-arguments host: %d of %d failed\n",failures,cases); return failures!=0;
}
