include config.mk

# Config values must come from config.mk, not untracked make command-line overrides.
CONFIG_KEYS := RESERVED_SECTORS SECTORS_PER_FAT SECTORS_PER_CLUSTER ROOT_DIR_ENTRIES TOTAL_SECTORS SECTOR_SIZE KERNEL_LOAD_ADDRESS KERNEL_BOOT_STACK_TOP KERNEL_TSS_STACK_TOP KERNEL_TSS_STACK_SIZE PROGRAM_LOAD_ADDRESS PROGRAM_LOAD_LIMIT USER_STACK_TOP USER_STACK_SIZE KERNEL_CODE_SELECTOR KERNEL_DATA_SELECTOR USER_CODE_SELECTOR USER_DATA_SELECTOR TSS_SELECTOR SYSCALL_VECTOR PIC_MASTER_VECTOR_BASE PIC_SLAVE_VECTOR_BASE TOTAL_INTERRUPTS SYSCALL_SUM SYSCALL_PRINT SYSCALL_GETKEY SYSCALL_PUTCHAR SYSCALL_MALLOC SYSCALL_FREE SYSCALL_PROCESS_LOAD_START SYSCALL_INVOKE_SYSTEM_COMMAND SYSCALL_GET_PROGRAM_ARGUMENTS SYSCALL_EXIT SYSCALL_PRINTC SYSCALL_TERMINAL_MOVE_CURSOR SYSCALL_SLEEP SYSCALL_FILE_OPEN SYSCALL_FILE_READ SYSCALL_FILE_WRITE SYSCALL_FILE_SEEK SYSCALL_FILE_STAT SYSCALL_FILE_CLOSE SYSCALL_GET_TICKS SYSCALL_UNLINK SYSCALL_RENAME SYSCALL_MKDIR SYSCALL_RMDIR SYSCALL_READDIR SYSCALL_OPEN_LONG SYSCALL_DEBUG_WRITE SYSCALL_DEBUG_EXIT KEY_UP KEY_DOWN KEY_LEFT KEY_RIGHT KEY_HOME KEY_END KEY_INSERT KEY_DELETE KEY_PAGE_UP KEY_PAGE_DOWN COMMAND_ARGUMENT_SIZE MAX_COMMAND_ARGUMENTS PROCESS_HEAP_LIMIT_BYTES ELF_FILE_LIMIT_BYTES PROGRAM_SEARCH_PATHS RORTHOX_NAME RORTHOX_VERSION QEMU_RAM_MIB DEBUG_EXIT_PORT
$(foreach key,$(CONFIG_KEYS),$(if $(filter command line,$(origin $(key))),$(error $(key) must be set in config.mk, not on the command line)))

FILES = ./build/kernel.asm.o ./build/arch/sys.o ./build/arch/pit.o ./build/arch/sys.asm.o ./build/arch/fpu.o ./build/arch/fpu.asm.o ./build/kernel.o ./build/arch/tty.o ./build/idt/idt.asm.o ./build/idt/idt.o ./build/memory/memory.o ./build/io/io.asm.o ./build/loader/formats/elfloader.o ./build/loader/formats/elf.o ./build/gdt/gdt.o ./build/gdt/gdt.asm.o ./build/memory/heap/heap.o ./build/memory/heap/kheap.o ./build/memory/paging/paging.o ./build/memory/paging/paging.asm.o ./build/isr80h/isr80h.o ./build/isr80h/heap.o ./build/keyboard/keyboard.o ./build/keyboard/classic.o ./build/isr80h/io.o ./build/isr80h/process.o ./build/isr80h/file.o ./build/isr80h/fs.o ./build/isr80h/misc.o ./build/disk/disk.o ./build/disk/streamer.o ./build/task/process.o ./build/task/task.o ./build/task/task.asm.o ./build/task/tss.asm.o ./build/fs/pparser.o ./build/fs/file.o ./build/fs/fat/fat16.o ./build/fs/fat/vfat.o ./build/string/string.o
INCLUDES = -I./kernel -Ibuild/config
# -MMD -MP: let the compiler record header dependencies (*.d) so editing a header rebuilds what uses it.
FLAGS = -g -ffreestanding -falign-jumps -falign-functions -falign-labels -falign-loops -fstrength-reduce -fomit-frame-pointer -finline-functions -Wno-unused-function -fno-builtin -Werror -Wno-unused-label -Wno-cpp -Wno-unused-parameter -nostdlib -nostartfiles -nodefaultlibs -Wall -O0 -Iinc -MMD -MP
# No compiler-emitted x87/MMX/SSE in supervisor code; the FPU context routines live in assembly.
KERNEL_FLAGS = $(FLAGS) -mgeneral-regs-only

# The boot sector occupies the first reserved sector.
KERNEL_SECTORS := $(shell echo $$(($(RESERVED_SECTORS) - 1)))
FAT1_SECTOR := $(RESERVED_SECTORS)
FAT2_SECTOR := $(shell echo $$(($(RESERVED_SECTORS) + $(SECTORS_PER_FAT))))
ROOT_SECTOR := $(shell echo $$(($(RESERVED_SECTORS) + 2 * $(SECTORS_PER_FAT))))

# Files copied into the FAT16 filesystem of the disk image (with mtools, no root needed).
IMAGE_FILES = ./programs/shell/build/shell.elf ./programs/blank/build/blank.elf

CONFIG_DIR := $(abspath build/config)
CONFIG_H := build/config/rorthox-config.h
CONFIG_INC := build/config/rorthox-config.inc
CONFIG_LD := build/config/rorthox-config.ld
CONFIG_ENV := build/config/rorthox-config.env

# Each rule writes one file in build/config, one value per line.
$(CONFIG_H): config.mk Makefile
	@mkdir -p build/config
	@printf '%s\n' \
		'#ifndef RORTHOX_BUILD_CONFIG_H' \
		'#define RORTHOX_BUILD_CONFIG_H' \
		'#define RORTHOX_SECTOR_SIZE $(SECTOR_SIZE)' \
		'#define RORTHOX_PROGRAM_VIRTUAL_ADDRESS $(PROGRAM_LOAD_ADDRESS)' \
		'#define RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT $(PROGRAM_LOAD_LIMIT)' \
		'#define USER_PROGRAM_STACK_SIZE $(USER_STACK_SIZE)' \
		'#define RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START $(USER_STACK_TOP)' \
		'#define RORTHOX_KERNEL_TSS_STACK_TOP $(KERNEL_TSS_STACK_TOP)' \
		'#define KERNEL_CODE_SELECTOR $(KERNEL_CODE_SELECTOR)' \
		'#define KERNEL_DATA_SELECTOR $(KERNEL_DATA_SELECTOR)' \
		'#define USER_CODE_SEGMENT $(USER_CODE_SELECTOR)' \
		'#define USER_DATA_SEGMENT $(USER_DATA_SELECTOR)' \
		'#define RORTHOX_TSS_SELECTOR $(TSS_SELECTOR)' \
		'#define RORTHOX_SYSCALL_VECTOR $(SYSCALL_VECTOR)' \
		'#define RORTHOX_PIC_MASTER_VECTOR_BASE $(PIC_MASTER_VECTOR_BASE)' \
		'#define RORTHOX_PIC_SLAVE_VECTOR_BASE $(PIC_SLAVE_VECTOR_BASE)' \
		'#define RORTHOX_TOTAL_INTERRUPTS $(TOTAL_INTERRUPTS)' \
		'#define SYSCALL_SUM $(SYSCALL_SUM)' \
		'#define SYSCALL_PRINT $(SYSCALL_PRINT)' \
		'#define SYSCALL_GETKEY $(SYSCALL_GETKEY)' \
		'#define SYSCALL_PUTCHAR $(SYSCALL_PUTCHAR)' \
		'#define SYSCALL_MALLOC $(SYSCALL_MALLOC)' \
		'#define SYSCALL_FREE $(SYSCALL_FREE)' \
		'#define SYSCALL_PROCESS_LOAD_START $(SYSCALL_PROCESS_LOAD_START)' \
		'#define SYSCALL_INVOKE_SYSTEM_COMMAND $(SYSCALL_INVOKE_SYSTEM_COMMAND)' \
		'#define SYSCALL_GET_PROGRAM_ARGUMENTS $(SYSCALL_GET_PROGRAM_ARGUMENTS)' \
		'#define SYSCALL_EXIT $(SYSCALL_EXIT)' \
		'#define SYSCALL_PRINTC $(SYSCALL_PRINTC)' \
		'#define SYSCALL_TERMINAL_MOVE_CURSOR $(SYSCALL_TERMINAL_MOVE_CURSOR)' \
		'#define SYSCALL_SLEEP $(SYSCALL_SLEEP)' \
		'#define SYSCALL_FILE_OPEN $(SYSCALL_FILE_OPEN)' \
		'#define SYSCALL_FILE_READ $(SYSCALL_FILE_READ)' \
		'#define SYSCALL_FILE_WRITE $(SYSCALL_FILE_WRITE)' \
		'#define SYSCALL_FILE_SEEK $(SYSCALL_FILE_SEEK)' \
		'#define SYSCALL_FILE_STAT $(SYSCALL_FILE_STAT)' \
		'#define SYSCALL_FILE_CLOSE $(SYSCALL_FILE_CLOSE)' \
		'#define SYSCALL_GET_TICKS $(SYSCALL_GET_TICKS)' \
		'#define SYSCALL_UNLINK $(SYSCALL_UNLINK)' \
		'#define SYSCALL_RENAME $(SYSCALL_RENAME)' \
		'#define SYSCALL_MKDIR $(SYSCALL_MKDIR)' \
		'#define SYSCALL_RMDIR $(SYSCALL_RMDIR)' \
		'#define SYSCALL_READDIR $(SYSCALL_READDIR)' \
		'#define SYSCALL_OPEN_LONG $(SYSCALL_OPEN_LONG)' \
		'#define SYSCALL_DEBUG_WRITE $(SYSCALL_DEBUG_WRITE)' \
		'#define SYSCALL_DEBUG_EXIT $(SYSCALL_DEBUG_EXIT)' \
		'#define RORTHOX_DEBUG_EXIT_PORT $(DEBUG_EXIT_PORT)' \
		$(foreach key,$(KEY_CONFIG_KEYS),'#define RORTHOX_$(key) $(strip $($(key)))') \
		'#define RORTHOX_COMMAND_ARGUMENT_SIZE $(COMMAND_ARGUMENT_SIZE)' \
		'#define RORTHOX_MAX_COMMAND_ARGUMENTS $(strip $(MAX_COMMAND_ARGUMENTS))' \
		'#define PROCESS_HEAP_LIMIT_BYTES $(strip $(PROCESS_HEAP_LIMIT_BYTES))' \
		'#define ELF_FILE_LIMIT_BYTES $(strip $(ELF_FILE_LIMIT_BYTES))' \
		'#define RORTHOX_PROGRAM_SEARCH_PATHS $(foreach path,$(strip $(PROGRAM_SEARCH_PATHS)),"$(path)",)' \
		'#define RORTHOX_NAME "$(RORTHOX_NAME)"' \
		'#define RORTHOX_VERSION "$(RORTHOX_VERSION)"' \
		'#endif' > $@.tmp
	@mv $@.tmp $@

$(CONFIG_INC): config.mk Makefile
	@mkdir -p build/config
	@printf '%s\n' \
		'%define RESERVED_SECTORS $(RESERVED_SECTORS)' \
		'%define SECTORS_PER_FAT $(SECTORS_PER_FAT)' \
		'%define SECTORS_PER_CLUSTER $(SECTORS_PER_CLUSTER)' \
		'%define ROOT_DIR_ENTRIES $(ROOT_DIR_ENTRIES)' \
		'%define TOTAL_SECTORS $(TOTAL_SECTORS)' \
		'%define KERNEL_SECTORS $(KERNEL_SECTORS)' \
		'%define SECTOR_SIZE $(SECTOR_SIZE)' \
		'%define KERNEL_LOAD_ADDRESS $(KERNEL_LOAD_ADDRESS)' \
		'%define KERNEL_BOOT_STACK_TOP $(KERNEL_BOOT_STACK_TOP)' \
		'%define KERNEL_CODE_SELECTOR $(KERNEL_CODE_SELECTOR)' \
		'%define KERNEL_DATA_SELECTOR $(KERNEL_DATA_SELECTOR)' \
		'%define USER_DATA_SELECTOR $(USER_DATA_SELECTOR)' \
		'%define SYSCALL_VECTOR $(SYSCALL_VECTOR)' \
		'%define PIC_MASTER_VECTOR_BASE $(PIC_MASTER_VECTOR_BASE)' \
		'%define PIC_SLAVE_VECTOR_BASE $(PIC_SLAVE_VECTOR_BASE)' \
		'%define TOTAL_INTERRUPTS $(TOTAL_INTERRUPTS)' \
		'%define SYSCALL_SUM $(SYSCALL_SUM)' \
		'%define SYSCALL_PRINT $(SYSCALL_PRINT)' \
		'%define SYSCALL_GETKEY $(SYSCALL_GETKEY)' \
		'%define SYSCALL_PUTCHAR $(SYSCALL_PUTCHAR)' \
		'%define SYSCALL_MALLOC $(SYSCALL_MALLOC)' \
		'%define SYSCALL_FREE $(SYSCALL_FREE)' \
		'%define SYSCALL_PROCESS_LOAD_START $(SYSCALL_PROCESS_LOAD_START)' \
		'%define SYSCALL_INVOKE_SYSTEM_COMMAND $(SYSCALL_INVOKE_SYSTEM_COMMAND)' \
		'%define SYSCALL_GET_PROGRAM_ARGUMENTS $(SYSCALL_GET_PROGRAM_ARGUMENTS)' \
		'%define SYSCALL_EXIT $(SYSCALL_EXIT)' \
		'%define SYSCALL_PRINTC $(SYSCALL_PRINTC)' \
		'%define SYSCALL_TERMINAL_MOVE_CURSOR $(SYSCALL_TERMINAL_MOVE_CURSOR)' \
		'%define SYSCALL_SLEEP $(SYSCALL_SLEEP)' \
		'%define SYSCALL_FILE_OPEN $(SYSCALL_FILE_OPEN)' \
		'%define SYSCALL_FILE_READ $(SYSCALL_FILE_READ)' \
		'%define SYSCALL_FILE_WRITE $(SYSCALL_FILE_WRITE)' \
		'%define SYSCALL_FILE_SEEK $(SYSCALL_FILE_SEEK)' \
		'%define SYSCALL_FILE_STAT $(SYSCALL_FILE_STAT)' \
		'%define SYSCALL_FILE_CLOSE $(SYSCALL_FILE_CLOSE)' \
		'%define SYSCALL_GET_TICKS $(SYSCALL_GET_TICKS)' \
		'%define SYSCALL_UNLINK $(SYSCALL_UNLINK)' \
		'%define SYSCALL_RENAME $(SYSCALL_RENAME)' \
		'%define SYSCALL_MKDIR $(SYSCALL_MKDIR)' \
		'%define SYSCALL_RMDIR $(SYSCALL_RMDIR)' \
		'%define SYSCALL_READDIR $(SYSCALL_READDIR)' \
		'%define SYSCALL_OPEN_LONG $(SYSCALL_OPEN_LONG)' \
		'%define SYSCALL_DEBUG_WRITE $(SYSCALL_DEBUG_WRITE)' \
		'%define SYSCALL_DEBUG_EXIT $(SYSCALL_DEBUG_EXIT)' > $@.tmp
	@mv $@.tmp $@

$(CONFIG_LD): config.mk Makefile
	@mkdir -p build/config
	@printf '%s\n' \
		'KERNEL_LOAD_ADDRESS = $(KERNEL_LOAD_ADDRESS);' \
		'PROGRAM_LOAD_ADDRESS = $(PROGRAM_LOAD_ADDRESS);' > $@.tmp
	@mv $@.tmp $@

$(CONFIG_ENV): config.mk Makefile
	@mkdir -p build/config
	@printf '%s\n' \
		'RORTHOX_NAME="$(RORTHOX_NAME)"' \
		'RORTHOX_VERSION="$(RORTHOX_VERSION)"' \
		'QEMU_RAM_MIB=$(QEMU_RAM_MIB)' \
		'DEBUG_EXIT_PORT=$(DEBUG_EXIT_PORT)' \
		'PROCESS_HEAP_LIMIT_BYTES=$(strip $(PROCESS_HEAP_LIMIT_BYTES))' \
		'ELF_FILE_LIMIT_BYTES=$(strip $(ELF_FILE_LIMIT_BYTES))' \
		'PIC_MASTER_VECTOR_BASE=$(PIC_MASTER_VECTOR_BASE)' \
		'PIC_SLAVE_VECTOR_BASE=$(PIC_SLAVE_VECTOR_BASE)' > $@.tmp
	@mv $@.tmp $@

NUMERIC_CONFIG_KEYS := $(filter-out RORTHOX_NAME RORTHOX_VERSION PROGRAM_SEARCH_PATHS,$(CONFIG_KEYS))
KEY_CONFIG_KEYS := KEY_UP KEY_DOWN KEY_LEFT KEY_RIGHT KEY_HOME KEY_END KEY_INSERT KEY_DELETE KEY_PAGE_UP KEY_PAGE_DOWN

# Quote each token before the shell sees it, including an invalid apostrophe.
shell_quote = '$(subst ','"'"',$(1))'
ifneq ($(shell set -- $(foreach path,$(strip $(PROGRAM_SEARCH_PATHS)),$(call shell_quote,$(path))); \
	[ "$$#" -ge 1 ] && [ "$$#" -le 4 ] || exit 1; \
	for path do \
		printf '%s\n' "$$path" | LC_ALL=C grep -Eq '^0:/([A-Za-z0-9._-]+/)*$$' || exit 1; \
		! printf '%s\n' "$$path" | LC_ALL=C grep -Eq '/\.\.?/' || exit 1; \
	done; echo valid),valid)
$(error PROGRAM_SEARCH_PATHS must contain 1..4 directory prefixes on disk 0 (e.g. 0:/ or 0:/bin/) with simple path components)
endif
ifneq ($(shell printf '%s\n' $(foreach key,$(NUMERIC_CONFIG_KEYS),'$(strip $($(key)))') | LC_ALL=C grep -Ec '^(0x[0-9a-fA-F]+|0|[1-9][0-9]*)$$'),$(words $(NUMERIC_CONFIG_KEYS)))
$(error numeric config.mk values must be hexadecimal (0x...) or decimal without leading zeros)
endif

ELF_ADDRESS_KEYS := PROGRAM_LOAD_ADDRESS PROGRAM_LOAD_LIMIT KERNEL_TSS_STACK_TOP KERNEL_TSS_STACK_SIZE KERNEL_BOOT_STACK_TOP USER_STACK_TOP USER_STACK_SIZE
ifneq ($(shell for n in $(foreach key,$(ELF_ADDRESS_KEYS),$(strip $($(key)))); do \
	[ $${#n} -le 10 ] || exit 1; \
	[ $$((n)) -le 4294967295 ] && [ $$((n % 4096)) -eq 0 ] || exit 1; \
	done; echo valid),valid)
$(error ELF window and stack boundaries must be page-aligned 32-bit values)
endif

ifneq ($(shell [ $$(( $(strip $(KERNEL_TSS_STACK_SIZE)) )) -gt 0 ] && \
	[ $$(( $(strip $(KERNEL_TSS_STACK_SIZE)) )) -le $$(( $(strip $(KERNEL_TSS_STACK_TOP)) )) ] && \
	[ $$(( $(strip $(PROGRAM_LOAD_LIMIT)) )) -gt $$(( $(strip $(PROGRAM_LOAD_ADDRESS)) )) ] && \
	[ $$(( $(strip $(PROGRAM_LOAD_LIMIT)) )) -le $$(( $(strip $(KERNEL_TSS_STACK_TOP)) - $(strip $(KERNEL_TSS_STACK_SIZE)) )) ] && \
	[ $$(( $(strip $(PROGRAM_LOAD_ADDRESS)) )) -ge $$(( $(strip $(USER_STACK_TOP)) )) ] && \
	[ $$(( $(strip $(PROGRAM_LOAD_ADDRESS)) )) -ge $$(( $(strip $(KERNEL_BOOT_STACK_TOP)) )) ] && echo valid),valid)
$(error ELF window must be above user/boot stacks and below the nonempty kernel entry-stack reservation)
endif
ifneq ($(shell [ $$(( $(strip $(USER_STACK_TOP)) - $(strip $(USER_STACK_SIZE)) )) -ge $$(( $(strip $(KERNEL_BOOT_STACK_TOP)) )) ] && echo valid),valid)
$(error user stack must not overlap the kernel boot stack)
endif

ifneq ($(shell [ $$(( $(COMMAND_ARGUMENT_SIZE) )) -ge 2 ] && echo valid),valid)
$(error COMMAND_ARGUMENT_SIZE must hold a character and terminator)
endif

# Bound the spelling before arithmetic so oversized values cannot wrap into range.
ifneq ($(shell n='$(strip $(MAX_COMMAND_ARGUMENTS))'; [ $${#n} -le 10 ] && \
	[ $$((n)) -ge 1 ] && [ $$((n)) -le 1023 ] && echo valid),valid)
$(error MAX_COMMAND_ARGUMENTS must be between 1 and 1023)
endif

# Check spelling length before arithmetic (both dash and bash can overflow on long values).
# The kernel header checks the real heap geometry; make only checks 32-bit page sizes.
ifneq ($(shell n='$(strip $(PROCESS_HEAP_LIMIT_BYTES))'; [ $${#n} -le 10 ] && \
	[ $$((n)) -gt 0 ] && [ $$((n)) -le 4294967295 ] && \
	[ $$((n % 4096)) -eq 0 ] && echo valid),valid)
$(error PROCESS_HEAP_LIMIT_BYTES must be a positive page multiple within 32-bit size range)
endif
ifneq ($(shell n='$(strip $(ELF_FILE_LIMIT_BYTES))'; [ $${#n} -le 10 ] && \
	[ $$((n)) -gt 0 ] && [ $$((n)) -le 4294967295 ] && \
	[ $$((n % 4096)) -eq 0 ] && echo valid),valid)
$(error ELF_FILE_LIMIT_BYTES must be a positive page multiple within 32-bit size range)
endif

SYSCALL_CONFIG_KEYS := SYSCALL_SUM SYSCALL_PRINT SYSCALL_GETKEY SYSCALL_PUTCHAR SYSCALL_MALLOC SYSCALL_FREE SYSCALL_PROCESS_LOAD_START SYSCALL_INVOKE_SYSTEM_COMMAND SYSCALL_GET_PROGRAM_ARGUMENTS SYSCALL_EXIT SYSCALL_PRINTC SYSCALL_TERMINAL_MOVE_CURSOR SYSCALL_SLEEP SYSCALL_FILE_OPEN SYSCALL_FILE_READ SYSCALL_FILE_WRITE SYSCALL_FILE_SEEK SYSCALL_FILE_STAT SYSCALL_FILE_CLOSE SYSCALL_GET_TICKS SYSCALL_UNLINK SYSCALL_RENAME SYSCALL_MKDIR SYSCALL_RMDIR SYSCALL_READDIR SYSCALL_OPEN_LONG SYSCALL_DEBUG_WRITE SYSCALL_DEBUG_EXIT
# Check the spelling length before shell arithmetic, then compare numeric values.
SYSCALL_NUMBERS := $(shell for n in $(foreach key,$(SYSCALL_CONFIG_KEYS),'$(strip $($(key)))'); do \
	[ $${#n} -le 10 ] || exit 1; echo $$((n)); done)
ifneq ($(words $(sort $(SYSCALL_NUMBERS))),28)
$(error syscall numbers must be distinct and at most 10 digits long)
endif

# The exit device takes 4 ports. They must stay clear of the ports the kernel and QEMU's pc
# machine use (PICs, PIT, keyboard, I/O delay, A20, CMOS, debugcon, FPU, ATA, VGA): there a
# kernel port write would end QEMU, or the other device would hide the exit device.
ifneq ($(shell n='$(strip $(DEBUG_EXIT_PORT))'; [ $${#n} -le 10 ] || exit 1; port=$$((n)); \
	if [ $$port -eq 0 ]; then echo valid; exit 0; fi; \
	[ $$port -gt 0 ] && [ $$port -le 65532 ] || exit 1; \
	for used in 0x20 0x21 0x40 0x41 0x42 0x43 0x60 0x64 0x70 0x71 0x80 0x92 0xa0 0xa1 0xe9 0xf0 \
		0x1f0 0x1f1 0x1f2 0x1f3 0x1f4 0x1f5 0x1f6 0x1f7 0x3f6 0x3d4 0x3d5; do \
		[ $$((used)) -lt $$port ] || [ $$((used)) -gt $$((port + 3)) ] || exit 1; \
	done; echo valid),valid)
$(error DEBUG_EXIT_PORT must be 0 (no device) or the first of 4 free I/O ports)
endif

# Special keys must not overlap byte-valued input or each other.
KEY_VALUES := $(shell for n in $(foreach key,$(KEY_CONFIG_KEYS),'$(strip $($(key)))'); do \
	[ $${#n} -le 10 ] || exit 1; value=$$((n)); \
	[ $$value -ge 256 ] && [ $$value -le 65535 ] || exit 1; \
	echo $$value; done)
ifneq ($(words $(sort $(KEY_VALUES))),10)
$(error key values must be distinct and between 0x100 and 0xFFFF)
endif

# x86 has 256 interrupt vectors (0 to 255). The length check comes first so a long number can't
# wrap around to 256 in the shell's 64-bit arithmetic.
ifneq ($(shell n=$(strip $(TOTAL_INTERRUPTS)); [ $${#n} -le 10 ] && [ $$((n)) -eq 256 ] && \
	[ $$(( $(SYSCALL_VECTOR) )) -lt $$(( $(TOTAL_INTERRUPTS) )) ] && \
	[ $$(( $(PIC_MASTER_VECTOR_BASE) + 8 )) -le $$(( $(TOTAL_INTERRUPTS) )) ] && \
	[ $$(( $(PIC_SLAVE_VECTOR_BASE) + 8 )) -le $$(( $(TOTAL_INTERRUPTS) )) ] && echo valid),valid)
$(error TOTAL_INTERRUPTS must be exactly 256, the number of x86 interrupt vectors, and cover the syscall and both PIC ranges)
endif

# PIC ICW2 bases are eight-vector aligned, disjoint and outside CPU exceptions.
ifneq ($(shell [ $$(( $(PIC_MASTER_VECTOR_BASE) % 8 )) -eq 0 ] && \
	[ $$(( $(PIC_SLAVE_VECTOR_BASE) % 8 )) -eq 0 ] && \
	[ $$(( $(PIC_MASTER_VECTOR_BASE) )) -ge 32 ] && \
	[ $$(( $(PIC_SLAVE_VECTOR_BASE) )) -ge 32 ] && \
	[ $$(( $(PIC_MASTER_VECTOR_BASE) + 8 )) -le 256 ] && \
	[ $$(( $(PIC_SLAVE_VECTOR_BASE) + 8 )) -le 256 ] && \
	( [ $$(( $(PIC_MASTER_VECTOR_BASE) + 8 )) -le $$(( $(PIC_SLAVE_VECTOR_BASE) )) ] || \
	  [ $$(( $(PIC_SLAVE_VECTOR_BASE) + 8 )) -le $$(( $(PIC_MASTER_VECTOR_BASE) )) ] ) && \
	[ $$(( $(SYSCALL_VECTOR) )) -ge 32 ] && \
	[ $$(( $(SYSCALL_VECTOR) )) -lt 256 ] && \
	( [ $$(( $(SYSCALL_VECTOR) )) -lt $$(( $(PIC_MASTER_VECTOR_BASE) )) ] || \
	  [ $$(( $(SYSCALL_VECTOR) )) -ge $$(( $(PIC_MASTER_VECTOR_BASE) + 8 )) ] ) && \
	( [ $$(( $(SYSCALL_VECTOR) )) -lt $$(( $(PIC_SLAVE_VECTOR_BASE) )) ] || \
	  [ $$(( $(SYSCALL_VECTOR) )) -ge $$(( $(PIC_SLAVE_VECTOR_BASE) + 8 )) ] ) && echo valid),valid)
$(error PIC bases must be aligned, outside exceptions, within 256 and disjoint; SYSCALL_VECTOR must be 32..255 and clear of both ranges)
endif

ifneq ($(SECTOR_SIZE),512)
$(error SECTOR_SIZE must be 512: the BPB and ATA driver support only 512-byte sectors)
endif
# The BPB's 8/16-bit fields, complete root sectors, FAT16 cluster range and
# FAT entry capacity must all describe the same fully backed disk image.
# Limit input spelling before shell arithmetic (dash can saturate on overflow).
ifneq ($(shell r='$(strip $(RESERVED_SECTORS))'; f='$(strip $(SECTORS_PER_FAT))'; \
 c='$(strip $(SECTORS_PER_CLUSTER))'; e='$(strip $(ROOT_DIR_ENTRIES))'; \
 t='$(strip $(TOTAL_SECTORS))'; \
 for n in "$$r" "$$f" "$$c" "$$e" "$$t"; do [ $${#n} -le 10 ] || exit 1; done; \
 r=$$((r)); f=$$((f)); c=$$((c)); e=$$((e)); t=$$((t)); \
 [ "$$r" -ge 2 ] && [ "$$r" -le 256 ] && \
 [ "$$f" -ge 1 ] && [ "$$f" -le 65535 ] && \
 [ "$$c" -ge 1 ] && [ "$$c" -le 64 ] && [ $$((c & (c - 1))) -eq 0 ] && \
 [ "$$e" -ge 16 ] && [ "$$e" -le 65520 ] && [ $$((e % 16)) -eq 0 ] && \
 [ "$$t" -ge 1 ] && [ "$$t" -le 65535 ] || exit 1; \
 data=$$((t - r - 2 * f - e / 16)); [ "$$data" -gt 0 ] && \
 [ $$((data % c)) -eq 0 ] || exit 1; clusters=$$((data / c)); \
 [ "$$clusters" -ge 4101 ] && [ "$$clusters" -le 65508 ] && \
 [ $$((clusters + 2)) -le $$((f * 256)) ] && echo valid),valid)
$(error FAT16 geometry must fit the BPB fields, sector-aligned root/data, both FATs and 16-cluster type margins)
endif
# Identity values are emitted into C strings and shell assignments.
ifneq ($(shell printf '%s\n' '$(RORTHOX_NAME)' '$(RORTHOX_VERSION)' | LC_ALL=C grep -Ec '^[A-Za-z0-9][A-Za-z0-9._-]*$$'),2)
$(error RORTHOX_NAME and RORTHOX_VERSION must use ASCII letters, digits, dots, underscores or hyphens)
endif

$(filter-out %.asm.o,$(FILES)): | $(CONFIG_H)

all: ./bin/os.bin

# Keep the ATA disk image and GRUB ISO in sync; the raw build needs no GRUB tools.
iso: all ./bin/rorthox.iso

.PHONY: iso_tools
iso_tools:
	@./scripts/check-iso-tools.sh

./bin/rorthox.iso: ./bin/kernel.bin ./kernel/boot/grub.cfg.in config.mk Makefile | iso_tools
	rm -rf build/iso
	mkdir -p build/iso/boot/grub
	cp ./bin/kernel.bin build/iso/boot/kernel.bin
	sed 's/@RORTHOX_NAME@/$(RORTHOX_NAME)/g' ./kernel/boot/grub.cfg.in > build/iso/boot/grub/grub.cfg
	grub-file --is-x86-multiboot ./bin/kernel.bin
	rm -f $@.tmp
	@if ! grub-mkrescue -d /usr/lib/grub/i386-pc -o $@.tmp build/iso; then rm -f $@.tmp; exit 1; fi
	mv $@.tmp $@

# Recursive user builds run first. Hash only the shipped program paths and bytes;
# refreshing the image on every make would erase files written into the disk.
.PHONY: image_files_check
image_files_check: | user_programs

build/config/image-files.sha256: image_files_check
	@mkdir -p build/config
	@sha256sum $(IMAGE_FILES) > $@.tmp
	@if ! cmp -s $@.tmp $@; then mv $@.tmp $@; else rm $@.tmp; fi

./bin/os.bin: ./bin/boot.bin ./bin/kernel.bin build/config/image-files.sha256
	rm -f $@
	cat ./bin/boot.bin ./bin/kernel.bin > $@
	# Pad the kernel area before sizing the fully backed FAT16 volume.
	truncate -s $$(( $(RESERVED_SECTORS) * $(SECTOR_SIZE) )) $@
	truncate -s $$(( $(TOTAL_SECTORS) * $(SECTOR_SIZE) )) $@
	# Mark FAT entries 0 and 1 (media byte 0xF8, end-of-chain) in both FAT copies.
	printf '\370\377\377\377' | dd of=$@ bs=$(SECTOR_SIZE) seek=$(FAT1_SECTOR) conv=notrunc status=none
	printf '\370\377\377\377' | dd of=$@ bs=$(SECTOR_SIZE) seek=$(FAT2_SECTOR) conv=notrunc status=none
	# A matching root label is required for a clean fsck.fat check.
	printf 'RORTHOX    \010' | dd of=$@ bs=$(SECTOR_SIZE) seek=$(ROOT_SECTOR) conv=notrunc status=none
	mcopy -i $@ $(IMAGE_FILES) ::
	# The shipped programs are read-only, so the file syscalls can't overwrite them.
	mattrib -i $@ +r $(addprefix ::,$(notdir $(IMAGE_FILES)))
	mdir -i $@ ::

./bin/kernel.bin: $(FILES) ./kernel/linker.ld $(CONFIG_LD) config.mk scripts/check-kernel-fpu.py
	python3 scripts/check-kernel-fpu.py $(FILES)
	i686-elf-ld -g -relocatable $(FILES) -o ./build/kernelfull.o
	i686-elf-gcc $(KERNEL_FLAGS) -Wl,-Map,./build/kernel.map -Wl,-L,$(CONFIG_DIR) -T ./kernel/linker.ld -o ./bin/kernel.bin -ffreestanding -O0 -nostdlib ./build/kernelfull.o
	@size=$$(wc -c < $@); max=$$(($(KERNEL_SECTORS) * $(SECTOR_SIZE))); \
	if [ $$size -gt $$max ]; then \
		echo "error: kernel.bin is $$size bytes but the bootloader loads only $$max ($(KERNEL_SECTORS) sectors)"; \
		rm -f $@; exit 1; \
	fi; echo "kernel.bin: $$size of $$max bytes"

./bin/boot.bin: ./kernel/boot/boot.asm $(CONFIG_INC)
	nasm -f bin -Ibuild/config/ ./kernel/boot/boot.asm -o ./bin/boot.bin

./build/kernel.asm.o: ./kernel/kernel.asm $(CONFIG_INC)
	nasm -f elf -g -Ibuild/config/ ./kernel/kernel.asm -o ./build/kernel.asm.o

./build/kernel.o: ./kernel/kernel.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/kernel.c -o ./build/kernel.o

./build/arch/tty.o: ./kernel/arch/i686/tty.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/tty.c -o ./build/arch/tty.o

./build/arch/sys.o: ./kernel/arch/i686/sys.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/sys.c -o ./build/arch/sys.o

./build/arch/pit.o: ./kernel/arch/i686/pit.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/pit.c -o ./build/arch/pit.o

./build/arch/sys.asm.o: ./kernel/arch/i686/sys.asm
	nasm -f elf -g ./kernel/arch/i686/sys.asm -o ./build/arch/sys.asm.o

./build/arch/fpu.o: ./kernel/arch/i686/fpu.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/fpu.c -o ./build/arch/fpu.o

./build/arch/fpu.asm.o: ./kernel/arch/i686/fpu.asm
	nasm -f elf -g ./kernel/arch/i686/fpu.asm -o ./build/arch/fpu.asm.o

./build/idt/idt.asm.o: ./kernel/idt/idt.asm $(CONFIG_INC)
	nasm -f elf -g -Ibuild/config/ ./kernel/idt/idt.asm -o ./build/idt/idt.asm.o

./build/loader/formats/elf.o: ./kernel/loader/formats/elf.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/loader/formats $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/loader/formats/elf.c -o ./build/loader/formats/elf.o

./build/loader/formats/elfloader.o: ./kernel/loader/formats/elfloader.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/loader/formats $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/loader/formats/elfloader.c -o ./build/loader/formats/elfloader.o

./build/gdt/gdt.o: ./kernel/gdt/gdt.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/gdt $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/gdt/gdt.c -o ./build/gdt/gdt.o

./build/gdt/gdt.asm.o: ./kernel/gdt/gdt.asm
	nasm -f elf -g ./kernel/gdt/gdt.asm -o ./build/gdt/gdt.asm.o

./build/isr80h/isr80h.o: ./kernel/isr80h/isr80h.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/isr80h.c -o ./build/isr80h/isr80h.o

./build/isr80h/heap.o: ./kernel/isr80h/heap.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/heap.c -o ./build/isr80h/heap.o

./build/isr80h/fs.o: ./kernel/isr80h/fs.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/fs.c -o ./build/isr80h/fs.o

./build/isr80h/misc.o: ./kernel/isr80h/misc.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/misc.c -o ./build/isr80h/misc.o

./build/isr80h/io.o: ./kernel/isr80h/io.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/io.c -o ./build/isr80h/io.o

./build/isr80h/file.o: ./kernel/isr80h/file.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/file.c -o ./build/isr80h/file.o

./build/isr80h/process.o: ./kernel/isr80h/process.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/process.c -o ./build/isr80h/process.o

./build/keyboard/keyboard.o: ./kernel/keyboard/keyboard.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/keyboard $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/keyboard/keyboard.c -o ./build/keyboard/keyboard.o

./build/keyboard/classic.o: ./kernel/keyboard/classic.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/keyboard $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/keyboard/classic.c -o ./build/keyboard/classic.o

./build/idt/idt.o: ./kernel/idt/idt.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/idt $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/idt/idt.c -o ./build/idt/idt.o

./build/memory/memory.o: ./kernel/memory/memory.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/memory $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/memory/memory.c -o ./build/memory/memory.o

./build/task/process.o: ./kernel/task/process.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/task $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/task/process.c -o ./build/task/process.o

./build/task/task.o: ./kernel/task/task.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/task $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/task/task.c -o ./build/task/task.o

./build/task/tss.asm.o: ./kernel/task/tss.asm
	nasm -f elf -g ./kernel/task/tss.asm -o ./build/task/tss.asm.o

./build/task/task.asm.o: ./kernel/task/task.asm $(CONFIG_INC)
	nasm -f elf -g -Ibuild/config/ ./kernel/task/task.asm -o ./build/task/task.asm.o

./build/io/io.asm.o: ./kernel/io/io.asm
	nasm -f elf -g ./kernel/io/io.asm -o ./build/io/io.asm.o

./build/memory/heap/heap.o: ./kernel/memory/heap/heap.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/memory/heap $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/memory/heap/heap.c -o ./build/memory/heap/heap.o

./build/memory/heap/kheap.o: ./kernel/memory/heap/kheap.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/memory/kheap $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/memory/heap/kheap.c -o ./build/memory/heap/kheap.o

./build/memory/paging/paging.o: ./kernel/memory/paging/paging.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/memory/paging $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/memory/paging/paging.c -o ./build/memory/paging/paging.o

./build/memory/paging/paging.asm.o: ./kernel/memory/paging/paging.asm
	nasm -f elf -g ./kernel/memory/paging/paging.asm -o ./build/memory/paging/paging.asm.o

./build/disk/disk.o: ./kernel/disk/disk.c
		i686-elf-gcc $(INCLUDES) -I ./kernel/disk $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/disk/disk.c -o ./build/disk/disk.o

./build/disk/streamer.o: ./kernel/disk/streamer.c
		i686-elf-gcc $(INCLUDES) -I ./kernel/disk $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/disk/streamer.c -o ./build/disk/streamer.o

./build/fs/fat/fat16.o: ./kernel/fs/fat/fat16.c Makefile
	i686-elf-gcc $(INCLUDES) -I ./kernel/fs -I ./kernel/fat $(KERNEL_FLAGS) -Os -std=gnu99 -c ./kernel/fs/fat/fat16.c -o ./build/fs/fat/fat16.o

./build/fs/fat/vfat.o: ./kernel/fs/fat/vfat.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/fs/fat/vfat.c -o ./build/fs/fat/vfat.o

./build/fs/file.o: ./kernel/fs/file.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/fs $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/fs/file.c -o ./build/fs/file.o

./build/fs/pparser.o: ./kernel/fs/pparser.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/fs $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/fs/pparser.c -o ./build/fs/pparser.o

./build/string/string.o: ./kernel/string/string.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/string $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/string/string.c -o ./build/string/string.o

# Test programs (syscheck.elf, heaptest.elf, heapfree.elf, oomtest.elf, pathtest.elf, printoom.elf, tasktest.elf, flagstest.elf, faulttest.elf, disktest.elf, fatchain.elf, elftest.elf, ttytest.elf, libtest.elf, looktest.elf, filetest.elf, fstest.elf, pagetest.elf, budget.elf, fputest.elf, taptest.elf) go only into the test images that scripts/tests/ build, not into IMAGE_FILES.
user_programs: | $(CONFIG_H) $(CONFIG_INC) $(CONFIG_LD) $(CONFIG_ENV)
	cd ./programs/stdlib && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/blank && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/shell && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/heaptest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/syscheck && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/heapfree && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/oomtest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/pathtest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/printoom && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/tasktest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/flagstest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/faulttest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/disktest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/fatchain && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/elftest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/ttytest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/libtest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/looktest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/filetest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/fstest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/pagetest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/budget && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/fputest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/taptest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all

user_programs_clean:
	cd ./programs/stdlib && $(MAKE) clean
	cd ./programs/blank && $(MAKE) clean
	cd ./programs/shell && $(MAKE) clean
	cd ./programs/heaptest && $(MAKE) clean
	cd ./programs/syscheck && $(MAKE) clean
	cd ./programs/heapfree && $(MAKE) clean
	cd ./programs/oomtest && $(MAKE) clean
	cd ./programs/pathtest && $(MAKE) clean
	cd ./programs/printoom && $(MAKE) clean
	cd ./programs/tasktest && $(MAKE) clean
	cd ./programs/flagstest && $(MAKE) clean
	cd ./programs/faulttest && $(MAKE) clean
	cd ./programs/disktest && $(MAKE) clean
	cd ./programs/fatchain && $(MAKE) clean
	cd ./programs/elftest && $(MAKE) clean
	cd ./programs/ttytest && $(MAKE) clean
	cd ./programs/libtest && $(MAKE) clean
	cd ./programs/looktest && $(MAKE) clean
	cd ./programs/filetest && $(MAKE) clean
	cd ./programs/fstest && $(MAKE) clean
	cd ./programs/pagetest && $(MAKE) clean
	cd ./programs/budget && $(MAKE) clean
	cd ./programs/fputest && $(MAKE) clean
	cd ./programs/taptest && $(MAKE) clean

# Boot the image headless in QEMU, type a command into the shell and check the output.
smoke: all
	./scripts/smoke.sh

# The smoke test plus every test in scripts/tests/ (each boots the OS in QEMU), TEST_JOBS at a time (as
# many as there are CPUs; TEST_JOBS=1 runs them one after the other). The GRUB ISO is built first when its
# tools are installed: the tests only read bin/ and build/, they never build anything.
TEST_JOBS ?= $(shell nproc 2> /dev/null || echo 1)
test: all
	@if ./scripts/check-iso-tools.sh > /dev/null 2>&1; then $(MAKE) --no-print-directory iso; fi
	./scripts/run-tests.sh -j $(TEST_JOBS)

clean: user_programs_clean
	rm -rf ./bin/boot.bin
	rm -rf ./bin/kernel.bin
	rm -rf ./bin/os.bin ./bin/rorthox.iso ./bin/rorthox.iso.tmp ./build/iso
	rm -rf ${FILES} $(FILES:.o=.d)
	rm -rf ./build/kernelfull.o ./build/kernel.map ./build/config ./build/smoke ./build/tests

.PHONY: all iso user_programs user_programs_clean smoke test clean

-include $(FILES:.o=.d)
