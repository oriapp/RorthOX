include config.mk

# Profile selection and derived paths must not be supplied as make overrides.
$(foreach key,PROFILES PROFILE_INDEX SYSCALL_PROFILES BUILD BIN PROGRAM_OUT,$(if $(filter command line environment override,$(origin $(key))),$(error $(key) is derived by the Makefile)))

PROFILE ?= test
ifneq ($(filter test smoke,$(MAKECMDGOALS)),)
ifneq ($(PROFILE),test)
$(error make test and make smoke require PROFILE=test)
endif
endif
ifneq ($(words $(PROFILE)),1)
$(error unknown PROFILE $(PROFILE); use debug, test or release)
endif
ifneq ($(filter $(PROFILE),$(PROFILES)),$(PROFILE))
$(error unknown PROFILE $(PROFILE); use debug, test or release)
endif
BUILD := $(if $(filter test,$(PROFILE)),build,out/$(PROFILE)/build)
BIN := $(if $(filter test,$(PROFILE)),bin,out/$(PROFILE)/bin)
PROFILE_INDEX := $(if $(filter debug,$(PROFILE)),1,$(if $(filter test,$(PROFILE)),2,3))
profile_value = $(word $(PROFILE_INDEX),$(strip $($(1))))
profile_bool = $(if $(filter y,$(call profile_value,$(1))),1,0)
PROFILE_SWITCHES := CONFIG_DEBUGCON CONFIG_TEST_HOOKS CONFIG_SERIAL CONFIG_KLOG_DEBUG CONFIG_HEAP_CHECKS
PROFILE_LEVEL := $(call profile_value,KLOG_CONSOLE_LEVEL)
LEVEL_NUMBER := $(if $(filter debug,$(PROFILE_LEVEL)),3,$(if $(filter info,$(PROFILE_LEVEL)),2,$(if $(filter warn,$(PROFILE_LEVEL)),1,0)))
$(foreach key,$(PROFILE_SWITCHES),$(if $(filter-out y n,$(call profile_value,$(key))),$(error invalid $(key) for $(PROFILE))))


# Config values must come from config.mk, not untracked make command-line overrides.
CONFIG_KEYS := RESERVED_SECTORS SECTORS_PER_FAT SECTORS_PER_CLUSTER ROOT_DIR_ENTRIES TOTAL_SECTORS SECTOR_SIZE KERNEL_LOAD_ADDRESS KERNEL_BOOT_STACK_TOP KERNEL_TSS_STACK_TOP KERNEL_TSS_STACK_SIZE PROGRAM_LOAD_ADDRESS PROGRAM_LOAD_LIMIT USER_STACK_TOP USER_STACK_SIZE KERNEL_CODE_SELECTOR KERNEL_DATA_SELECTOR USER_CODE_SELECTOR USER_DATA_SELECTOR TSS_SELECTOR SYSCALL_VECTOR PIC_MASTER_VECTOR_BASE PIC_SLAVE_VECTOR_BASE TOTAL_INTERRUPTS KEY_UP KEY_DOWN KEY_LEFT KEY_RIGHT KEY_HOME KEY_END KEY_INSERT KEY_DELETE KEY_PAGE_UP KEY_PAGE_DOWN COMMAND_ARGUMENT_SIZE MAX_COMMAND_ARGUMENTS PROCESS_HEAP_LIMIT_BYTES ELF_FILE_LIMIT_BYTES PROGRAM_SEARCH_PATHS RORTHOX_NAME RORTHOX_VERSION QEMU_RAM_MIB DEBUG_EXIT_PORT SERIAL_PORT $(PROFILE_SWITCHES) KLOG_CONSOLE_LEVEL
$(foreach key,$(CONFIG_KEYS),$(if $(filter command line environment override,$(origin $(key))),$(error $(key) must be set in config.mk, not on the command line)))

FILES = $(BUILD)/kernel.asm.o $(BUILD)/kernel.o $(BUILD)/arch/sys.o $(BUILD)/arch/panic.o $(BUILD)/arch/pit.o $(BUILD)/arch/sys.asm.o $(BUILD)/arch/fpu.o $(BUILD)/arch/fpu.asm.o $(BUILD)/arch/syscall.o $(BUILD)/arch/tty.o $(BUILD)/arch/console.o $(BUILD)/arch/serial.o $(BUILD)/idt/idt.asm.o $(BUILD)/idt/idt.o $(BUILD)/memory/memory.o $(BUILD)/io/io.asm.o $(BUILD)/loader/formats/elfloader.o $(BUILD)/loader/formats/elf.o $(BUILD)/gdt/gdt.o $(BUILD)/gdt/gdt.asm.o $(BUILD)/memory/heap/heap.o $(BUILD)/memory/heap/kheap.o $(BUILD)/memory/paging/paging.o $(BUILD)/memory/paging/paging.asm.o $(BUILD)/isr80h/isr80h.o $(BUILD)/isr80h/heap.o $(BUILD)/isr80h/io.o $(BUILD)/isr80h/process.o $(BUILD)/isr80h/file.o $(BUILD)/isr80h/fs.o $(BUILD)/isr80h/misc.o $(BUILD)/isr80h/klog.o $(if $(filter 1,$(call profile_bool,CONFIG_TEST_HOOKS)),$(BUILD)/isr80h/debug.o) $(BUILD)/keyboard/keyboard.o $(BUILD)/keyboard/classic.o $(BUILD)/disk/disk.o $(BUILD)/disk/streamer.o $(BUILD)/task/process.o $(BUILD)/task/task.o $(BUILD)/task/task.asm.o $(BUILD)/task/tss.o $(BUILD)/task/tss.asm.o $(BUILD)/fs/pparser.o $(BUILD)/fs/file.o $(BUILD)/fs/fat/fat16.o $(BUILD)/fs/fat/vfat.o $(BUILD)/string/string.o $(BUILD)/klog/klog.o $(BUILD)/klog/protocol.o $(BUILD)/boot/args.o $(BUILD)/boot/cmdline.o
INCLUDES = -I./kernel -I./include -I$(BUILD)/config
# -MMD -MP: let the compiler record header dependencies (*.d) so editing a header rebuilds what uses it.
FLAGS = -g -ffreestanding -falign-jumps -falign-functions -falign-labels -falign-loops -fstrength-reduce -fno-omit-frame-pointer -finline-functions -Wno-unused-function -fno-builtin -Werror -Wno-unused-label -Wno-cpp -Wno-unused-parameter -nostdlib -nostartfiles -nodefaultlibs -Wall -O0 -Iinc -MMD -MP
# No compiler-emitted x87/MMX/SSE in supervisor code; the FPU context routines live in assembly.
KERNEL_FLAGS = $(FLAGS) -mgeneral-regs-only -Wformat-security

# The boot sector occupies the first reserved sector.
KERNEL_SECTORS := $(shell echo $$(($(RESERVED_SECTORS) - 1)))
FAT1_SECTOR := $(RESERVED_SECTORS)
FAT2_SECTOR := $(shell echo $$(($(RESERVED_SECTORS) + $(SECTORS_PER_FAT))))
ROOT_SECTOR := $(shell echo $$(($(RESERVED_SECTORS) + 2 * $(SECTORS_PER_FAT))))

# Files copied into the FAT16 filesystem of the disk image (with mtools, no root needed).
IMAGE_FILES = $(if $(filter test,$(PROFILE)),./programs/shell/build/shell.elf ./programs/blank/build/blank.elf ./programs/dmesg/build/dmesg.elf,out/$(PROFILE)/programs/shell/build/shell.elf out/$(PROFILE)/programs/blank/build/blank.elf out/$(PROFILE)/programs/dmesg/build/dmesg.elf)

PROGRAM_OUT := $(if $(filter test,$(PROFILE)),.,out/$(PROFILE))
CONFIG_DIR := $(abspath $(BUILD)/config)
comma := ,
SYSCALL_PROFILES := all$(if $(filter 1,$(call profile_bool,CONFIG_TEST_HOOKS)),$(comma)test)
CONFIG_H := $(BUILD)/config/rorthox-config.h
CONFIG_INC := $(BUILD)/config/rorthox-config.inc
CONFIG_LD := $(BUILD)/config/rorthox-config.ld
CONFIG_ENV := $(BUILD)/config/rorthox-config.env

# Each rule writes one file in $(BUILD)/config, one value per line.
$(BUILD)/config/syscalls.stamp: include/rorthox/syscalls.tbl scripts/gen-syscalls.py config.mk Makefile
	@mkdir -p $(BUILD)/config
	@python3 scripts/gen-syscalls.py --table $< --out $(BUILD)/config --profiles $(SYSCALL_PROFILES)
	@touch $@

.PHONY: syscall-docs
syscall-docs: $(BUILD)/config/syscalls.stamp
	@python3 scripts/gen-syscalls.py --table include/rorthox/syscalls.tbl --out $(BUILD)/config --profiles $(SYSCALL_PROFILES) --docs docs/syscalls.md

$(CONFIG_H): config.mk Makefile $(BUILD)/config/syscalls.stamp
	@mkdir -p $(BUILD)/config
	@printf '%s\n' \
		'#ifndef RORTHOX_BUILD_CONFIG_H' \
		'#define RORTHOX_BUILD_CONFIG_H' \
		'#define RORTHOX_SECTOR_SIZE $(SECTOR_SIZE)' \
		'#define RORTHOX_PROGRAM_VIRTUAL_ADDRESS $(PROGRAM_LOAD_ADDRESS)' \
		'#define RORTHOX_PROGRAM_VIRTUAL_ADDRESS_LIMIT $(PROGRAM_LOAD_LIMIT)' \
		'#define USER_PROGRAM_STACK_SIZE $(USER_STACK_SIZE)' \
		'#define RORTHOX_PROGRAM_VIRTUAL_STACK_ADDRESS_START $(USER_STACK_TOP)' \
		'#define RORTHOX_KERNEL_TSS_STACK_TOP $(KERNEL_TSS_STACK_TOP)' \
		'#define RORTHOX_KERNEL_TSS_STACK_SIZE $(KERNEL_TSS_STACK_SIZE)' \
		'#define RORTHOX_KERNEL_BOOT_STACK_TOP $(KERNEL_BOOT_STACK_TOP)' \
		'#define RORTHOX_KERNEL_LOAD_ADDRESS $(KERNEL_LOAD_ADDRESS)' \
		'#define KERNEL_CODE_SELECTOR $(KERNEL_CODE_SELECTOR)' \
		'#define KERNEL_DATA_SELECTOR $(KERNEL_DATA_SELECTOR)' \
		'#define USER_CODE_SEGMENT $(USER_CODE_SELECTOR)' \
		'#define USER_DATA_SEGMENT $(USER_DATA_SELECTOR)' \
		'#define RORTHOX_TSS_SELECTOR $(TSS_SELECTOR)' \
		'#define RORTHOX_SYSCALL_VECTOR $(SYSCALL_VECTOR)' \
		'#include "rorthox-syscalls.h"' \
		'#define RORTHOX_PIC_MASTER_VECTOR_BASE $(PIC_MASTER_VECTOR_BASE)' \
		'#define RORTHOX_PIC_SLAVE_VECTOR_BASE $(PIC_SLAVE_VECTOR_BASE)' \
		'#define RORTHOX_TOTAL_INTERRUPTS $(TOTAL_INTERRUPTS)' \
		'#define RORTHOX_DEBUG_EXIT_PORT $(DEBUG_EXIT_PORT)' \
		'#define RORTHOX_SERIAL_PORT $(SERIAL_PORT)' \
		'#define RORTHOX_PROFILE "$(PROFILE)"' \
		$(foreach key,$(PROFILE_SWITCHES),'#define $(key) $(call profile_bool,$(key))') \
		'#define KLOG_CONSOLE_LEVEL $(LEVEL_NUMBER)' \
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

$(CONFIG_INC): config.mk Makefile $(BUILD)/config/syscalls.stamp
	@mkdir -p $(BUILD)/config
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
		'%include "rorthox-syscalls.inc"' \
		'%define PIC_MASTER_VECTOR_BASE $(PIC_MASTER_VECTOR_BASE)' \
		'%define PIC_SLAVE_VECTOR_BASE $(PIC_SLAVE_VECTOR_BASE)' \
		'%define TOTAL_INTERRUPTS $(TOTAL_INTERRUPTS)' \
		$(foreach key,$(PROFILE_SWITCHES),'%define $(key) $(call profile_bool,$(key))') \
		'%define RORTHOX_PROFILE "$(PROFILE)"' \
		'%define KLOG_CONSOLE_LEVEL $(LEVEL_NUMBER)' > $@.tmp
	@mv $@.tmp $@

$(CONFIG_LD): config.mk Makefile
	@mkdir -p $(BUILD)/config
	@printf '%s\n' \
		'KERNEL_LOAD_ADDRESS = $(KERNEL_LOAD_ADDRESS);' \
		'PROGRAM_LOAD_ADDRESS = $(PROGRAM_LOAD_ADDRESS);' > $@.tmp
	@mv $@.tmp $@

$(CONFIG_ENV): config.mk Makefile
	@mkdir -p $(BUILD)/config
	@printf '%s\n' \
		'RORTHOX_NAME="$(RORTHOX_NAME)"' \
		'RORTHOX_VERSION="$(RORTHOX_VERSION)"' \
		'QEMU_RAM_MIB=$(QEMU_RAM_MIB)' \
		'DEBUG_EXIT_PORT=$(DEBUG_EXIT_PORT)' \
		'RORTHOX_PROFILE=$(PROFILE)' \
		'KLOG_CONSOLE_LEVEL=$(LEVEL_NUMBER)' \
		$(foreach key,$(PROFILE_SWITCHES),'$(key)=$(call profile_bool,$(key))') \
		'PROCESS_HEAP_LIMIT_BYTES=$(strip $(PROCESS_HEAP_LIMIT_BYTES))' \
		'ELF_FILE_LIMIT_BYTES=$(strip $(ELF_FILE_LIMIT_BYTES))' \
		'PIC_MASTER_VECTOR_BASE=$(PIC_MASTER_VECTOR_BASE)' \
		'PIC_SLAVE_VECTOR_BASE=$(PIC_SLAVE_VECTOR_BASE)' > $@.tmp
	@mv $@.tmp $@

NUMERIC_CONFIG_KEYS := $(filter-out RORTHOX_NAME RORTHOX_VERSION PROGRAM_SEARCH_PATHS $(PROFILE_SWITCHES) KLOG_CONSOLE_LEVEL,$(CONFIG_KEYS))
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

# The serial console is a 16550 at one of the 4 PC COM port bases (8 ports each).
ifneq ($(shell n='$(strip $(SERIAL_PORT))'; [ $${#n} -le 10 ] || exit 1; \
	case $$((n)) in (1016|760|1000|744) echo valid;; esac),valid)
$(error SERIAL_PORT must be 0x3f8, 0x2f8, 0x3e8 or 0x2e8)
endif

# The exit device takes 4 ports. They must stay clear of the ports the kernel and QEMU's pc
# machine use (PICs, PIT, keyboard, I/O delay, A20, CMOS, debugcon, FPU, ATA, VGA, the serial
# console): there a kernel port write would end QEMU, or the other device would hide the exit device.
ifneq ($(shell n='$(strip $(DEBUG_EXIT_PORT))'; [ $${#n} -le 10 ] || exit 1; port=$$((n)); \
	if [ $$port -eq 0 ]; then echo valid; exit 0; fi; \
	[ $$port -gt 0 ] && [ $$port -le 65532 ] || exit 1; \
	serial=$$(($(strip $(SERIAL_PORT)))); \
	for used in 0x20 0x21 0x40 0x41 0x42 0x43 0x60 0x64 0x70 0x71 0x80 0x92 0xa0 0xa1 0xe9 0xf0 \
		0x1f0 0x1f1 0x1f2 0x1f3 0x1f4 0x1f5 0x1f6 0x1f7 0x3f6 0x3d4 0x3d5 \
		$$serial $$((serial + 1)) $$((serial + 2)) $$((serial + 3)) \
		$$((serial + 4)) $$((serial + 5)) $$((serial + 6)) $$((serial + 7)); do \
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

ifneq ($(filter $(call profile_value,KLOG_CONSOLE_LEVEL),debug info warn err),$(call profile_value,KLOG_CONSOLE_LEVEL))
$(error invalid KLOG_CONSOLE_LEVEL for $(PROFILE))
endif

$(filter-out %.asm.o,$(FILES)): | $(CONFIG_H)

all: $(BIN)/os.bin $(BIN)/kernel.debug

$(BIN) $(BUILD)/arch $(BUILD)/idt $(BUILD)/memory/heap $(BUILD)/memory/paging $(BUILD)/loader/formats $(BUILD)/gdt $(BUILD)/isr80h $(BUILD)/keyboard $(BUILD)/io $(BUILD)/disk $(BUILD)/task $(BUILD)/fs/fat $(BUILD)/string $(BUILD)/klog $(BUILD)/boot:
	@mkdir -p $@

$(FILES) $(BIN)/boot.bin: | $(BIN) $(BUILD)/arch $(BUILD)/idt $(BUILD)/memory/heap $(BUILD)/memory/paging $(BUILD)/loader/formats $(BUILD)/gdt $(BUILD)/isr80h $(BUILD)/keyboard $(BUILD)/io $(BUILD)/disk $(BUILD)/task $(BUILD)/fs/fat $(BUILD)/string $(BUILD)/klog $(BUILD)/boot
$(BIN)/kernel.bin: | $(BIN)

# Keep the ATA disk image and GRUB ISO in sync; the raw build needs no GRUB tools.
iso: all $(BIN)/rorthox.iso

.PHONY: iso_tools
iso_tools:
	@./scripts/check-iso-tools.sh

$(BIN)/rorthox.iso: $(BIN)/kernel.bin ./kernel/boot/grub.cfg.in config.mk Makefile | iso_tools
	rm -rf $(BUILD)/iso
	mkdir -p $(BUILD)/iso/boot/grub
	cp $(BIN)/kernel.bin $(BUILD)/iso/boot/kernel.bin
	sed 's/@RORTHOX_NAME@/$(RORTHOX_NAME)/g' ./kernel/boot/grub.cfg.in > $(BUILD)/iso/boot/grub/grub.cfg
	grub-file --is-x86-multiboot $(BIN)/kernel.bin
	rm -f $@.tmp
	@if ! grub-mkrescue -d /usr/lib/grub/i386-pc -o $@.tmp $(BUILD)/iso; then rm -f $@.tmp; exit 1; fi
	mv $@.tmp $@

# Recursive user builds run first. Hash only the shipped program paths and bytes;
# refreshing the image on every make would erase files written into the disk.
.PHONY: image_files_check
image_files_check: | user_programs

$(BUILD)/config/image-files.sha256: image_files_check
	@mkdir -p $(BUILD)/config
	@sha256sum $(IMAGE_FILES) > $@.tmp
	@if ! cmp -s $@.tmp $@; then mv $@.tmp $@; else rm $@.tmp; fi

$(BIN)/os.bin: $(BIN)/boot.bin $(BIN)/kernel.bin $(BUILD)/config/image-files.sha256
	rm -f $@
	cat $(BIN)/boot.bin $(BIN)/kernel.bin > $@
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

$(BIN)/kernel.bin: $(FILES) ./kernel/linker.ld $(CONFIG_LD) config.mk scripts/check-kernel-fpu.py
	python3 scripts/check-kernel-fpu.py $(FILES)
	i686-elf-ld -g -relocatable $(FILES) -o $(BUILD)/kernelfull.o
	i686-elf-gcc $(KERNEL_FLAGS) -Wl,-Map,$(BUILD)/kernel.map -Wl,-L,$(CONFIG_DIR) -T ./kernel/linker.ld -o $(BIN)/kernel.bin -ffreestanding -O0 -nostdlib $(BUILD)/kernelfull.o
	@size=$$(wc -c < $@); max=$$(($(KERNEL_SECTORS) * $(SECTOR_SIZE))); \
	if [ $$size -gt $$max ]; then \
		echo "error: kernel.bin is $$size bytes but the bootloader loads only $$max ($(KERNEL_SECTORS) sectors)"; \
		rm -f $@; exit 1; \
	fi; echo "kernel.bin: $$size of $$max bytes"

# The same link as an ELF file, for gdb and scripts/symbolize.sh. Its bytes must be kernel.bin's,
# or the addresses in a panic report would name the wrong code.
$(BUILD)/kernel.elf: $(BIN)/kernel.bin
	i686-elf-gcc $(KERNEL_FLAGS) -Wl,--oformat,elf32-i386 -Wl,-L,$(CONFIG_DIR) -T ./kernel/linker.ld -o $@ -ffreestanding -O0 -nostdlib $(BUILD)/kernelfull.o
	i686-elf-objcopy -O binary $@ $@.bin
	@cmp -s $@.bin $(BIN)/kernel.bin || { echo "error: $@ doesn't hold the bytes of $(BIN)/kernel.bin"; rm -f $@ $@.bin $(BIN)/kernel.bin; exit 1; }
	rm -f $@.bin

$(BIN)/kernel.debug: $(BUILD)/kernel.elf
	i686-elf-objcopy --only-keep-debug $< $@

$(BIN)/boot.bin: ./kernel/boot/boot.asm $(CONFIG_INC)
	nasm -f bin -I$(BUILD)/config/ ./kernel/boot/boot.asm -o $(BIN)/boot.bin

$(BUILD)/kernel.asm.o: ./kernel/kernel.asm $(CONFIG_INC)
	nasm -f elf -g -I$(BUILD)/config/ ./kernel/kernel.asm -o $(BUILD)/kernel.asm.o

$(BUILD)/kernel.o: ./kernel/kernel.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/kernel.c -o $(BUILD)/kernel.o

$(BUILD)/arch/tty.o: ./kernel/arch/i686/tty.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/tty.c -o $(BUILD)/arch/tty.o

$(BUILD)/arch/console.o: ./kernel/arch/i686/console.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/console.c -o $(BUILD)/arch/console.o

$(BUILD)/arch/serial.o: ./kernel/arch/i686/serial.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/serial.c -o $(BUILD)/arch/serial.o

$(BUILD)/arch/sys.o: ./kernel/arch/i686/sys.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/sys.c -o $(BUILD)/arch/sys.o

$(BUILD)/arch/panic.o: ./kernel/arch/i686/panic.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/panic.c -o $(BUILD)/arch/panic.o

$(BUILD)/arch/pit.o: ./kernel/arch/i686/pit.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/pit.c -o $(BUILD)/arch/pit.o

$(BUILD)/arch/sys.asm.o: ./kernel/arch/i686/sys.asm
	nasm -f elf -g ./kernel/arch/i686/sys.asm -o $(BUILD)/arch/sys.asm.o

$(BUILD)/arch/fpu.o: ./kernel/arch/i686/fpu.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/fpu.c -o $(BUILD)/arch/fpu.o

$(BUILD)/arch/fpu.asm.o: ./kernel/arch/i686/fpu.asm
	nasm -f elf -g ./kernel/arch/i686/fpu.asm -o $(BUILD)/arch/fpu.asm.o

$(BUILD)/arch/syscall.o: ./kernel/arch/i686/syscall.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/arch/i686/syscall.c -o $(BUILD)/arch/syscall.o

$(BUILD)/idt/idt.asm.o: ./kernel/idt/idt.asm $(CONFIG_INC)
	nasm -f elf -g -I$(BUILD)/config/ ./kernel/idt/idt.asm -o $(BUILD)/idt/idt.asm.o

$(BUILD)/loader/formats/elf.o: ./kernel/loader/formats/elf.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/loader/formats $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/loader/formats/elf.c -o $(BUILD)/loader/formats/elf.o

$(BUILD)/loader/formats/elfloader.o: ./kernel/loader/formats/elfloader.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/loader/formats $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/loader/formats/elfloader.c -o $(BUILD)/loader/formats/elfloader.o

$(BUILD)/gdt/gdt.o: ./kernel/gdt/gdt.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/gdt $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/gdt/gdt.c -o $(BUILD)/gdt/gdt.o

$(BUILD)/gdt/gdt.asm.o: ./kernel/gdt/gdt.asm
	nasm -f elf -g ./kernel/gdt/gdt.asm -o $(BUILD)/gdt/gdt.asm.o

$(BUILD)/isr80h/isr80h.o: ./kernel/isr80h/isr80h.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/isr80h.c -o $(BUILD)/isr80h/isr80h.o

$(BUILD)/isr80h/heap.o: ./kernel/isr80h/heap.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/heap.c -o $(BUILD)/isr80h/heap.o

$(BUILD)/isr80h/fs.o: ./kernel/isr80h/fs.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/fs.c -o $(BUILD)/isr80h/fs.o

$(BUILD)/isr80h/debug.o: ./kernel/isr80h/debug.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c $< -o $@

$(BUILD)/isr80h/misc.o: ./kernel/isr80h/misc.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/misc.c -o $(BUILD)/isr80h/misc.o

$(BUILD)/isr80h/klog.o: ./kernel/isr80h/klog.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c $< -o $@

$(BUILD)/isr80h/io.o: ./kernel/isr80h/io.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/io.c -o $(BUILD)/isr80h/io.o

$(BUILD)/isr80h/file.o: ./kernel/isr80h/file.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/file.c -o $(BUILD)/isr80h/file.o

$(BUILD)/isr80h/process.o: ./kernel/isr80h/process.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/isr80h $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/isr80h/process.c -o $(BUILD)/isr80h/process.o

$(BUILD)/keyboard/keyboard.o: ./kernel/keyboard/keyboard.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/keyboard $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/keyboard/keyboard.c -o $(BUILD)/keyboard/keyboard.o

$(BUILD)/keyboard/classic.o: ./kernel/keyboard/classic.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/keyboard $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/keyboard/classic.c -o $(BUILD)/keyboard/classic.o

$(BUILD)/idt/idt.o: ./kernel/idt/idt.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/idt $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/idt/idt.c -o $(BUILD)/idt/idt.o

$(BUILD)/memory/memory.o: ./kernel/memory/memory.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/memory $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/memory/memory.c -o $(BUILD)/memory/memory.o

$(BUILD)/task/process.o: ./kernel/task/process.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/task $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/task/process.c -o $(BUILD)/task/process.o

$(BUILD)/task/task.o: ./kernel/task/task.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/task $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/task/task.c -o $(BUILD)/task/task.o

$(BUILD)/task/tss.o: ./kernel/task/tss.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/task $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/task/tss.c -o $(BUILD)/task/tss.o

$(BUILD)/task/tss.asm.o: ./kernel/task/tss.asm
	nasm -f elf -g ./kernel/task/tss.asm -o $(BUILD)/task/tss.asm.o

$(BUILD)/task/task.asm.o: ./kernel/task/task.asm $(CONFIG_INC)
	nasm -f elf -g -I$(BUILD)/config/ ./kernel/task/task.asm -o $(BUILD)/task/task.asm.o

$(BUILD)/io/io.asm.o: ./kernel/io/io.asm
	nasm -f elf -g ./kernel/io/io.asm -o $(BUILD)/io/io.asm.o

$(BUILD)/memory/heap/heap.o: ./kernel/memory/heap/heap.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/memory/heap $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/memory/heap/heap.c -o $(BUILD)/memory/heap/heap.o

$(BUILD)/memory/heap/kheap.o: ./kernel/memory/heap/kheap.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/memory/kheap $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/memory/heap/kheap.c -o $(BUILD)/memory/heap/kheap.o

$(BUILD)/memory/paging/paging.o: ./kernel/memory/paging/paging.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/memory/paging $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/memory/paging/paging.c -o $(BUILD)/memory/paging/paging.o

$(BUILD)/memory/paging/paging.asm.o: ./kernel/memory/paging/paging.asm
	nasm -f elf -g ./kernel/memory/paging/paging.asm -o $(BUILD)/memory/paging/paging.asm.o

$(BUILD)/disk/disk.o: ./kernel/disk/disk.c
		i686-elf-gcc $(INCLUDES) -I ./kernel/disk $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/disk/disk.c -o $(BUILD)/disk/disk.o

$(BUILD)/disk/streamer.o: ./kernel/disk/streamer.c
		i686-elf-gcc $(INCLUDES) -I ./kernel/disk $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/disk/streamer.c -o $(BUILD)/disk/streamer.o

# -Os lets GCC leave small functions without a frame and set one up only after a first branch
# (shrink-wrapping), so a panic backtrace through fat16.c can miss a function's direct caller.
$(BUILD)/fs/fat/fat16.o: ./kernel/fs/fat/fat16.c Makefile
	i686-elf-gcc $(INCLUDES) -I ./kernel/fs -I ./kernel/fat $(KERNEL_FLAGS) -Os -std=gnu99 -c ./kernel/fs/fat/fat16.c -o $(BUILD)/fs/fat/fat16.o

$(BUILD)/fs/fat/vfat.o: ./kernel/fs/fat/vfat.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/fs/fat/vfat.c -o $(BUILD)/fs/fat/vfat.o

$(BUILD)/fs/file.o: ./kernel/fs/file.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/fs $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/fs/file.c -o $(BUILD)/fs/file.o

$(BUILD)/fs/pparser.o: ./kernel/fs/pparser.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/fs $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/fs/pparser.c -o $(BUILD)/fs/pparser.o

$(BUILD)/string/string.o: ./kernel/string/string.c
	i686-elf-gcc $(INCLUDES) -I ./kernel/string $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/string/string.c -o $(BUILD)/string/string.o

$(BUILD)/klog/klog.o: ./kernel/klog/klog.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/klog/klog.c -o $(BUILD)/klog/klog.o

$(BUILD)/klog/protocol.o: ./kernel/klog/protocol.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/klog/protocol.c -o $(BUILD)/klog/protocol.o

$(BUILD)/boot/args.o: ./kernel/boot/args.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/boot/args.c -o $(BUILD)/boot/args.o

$(BUILD)/boot/cmdline.o: ./kernel/boot/cmdline.c
	i686-elf-gcc $(INCLUDES) $(KERNEL_FLAGS) -std=gnu99 -c ./kernel/boot/cmdline.c -o $(BUILD)/boot/cmdline.o

# Test programs (syscheck.elf, heaptest.elf, heapfree.elf, oomtest.elf, pathtest.elf, printoom.elf, tasktest.elf, flagstest.elf, faulttest.elf, disktest.elf, fatchain.elf, elftest.elf, ttytest.elf, libtest.elf, looktest.elf, filetest.elf, fstest.elf, pagetest.elf, budget.elf, fputest.elf, taptest.elf, klogtest.elf, profprobe.elf) go only into the test images that scripts/tests/ build, not into IMAGE_FILES.
user_programs: | $(CONFIG_H) $(CONFIG_INC) $(CONFIG_LD) $(CONFIG_ENV)
	cd ./programs/stdlib && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" BUILD_DIR="$(abspath $(PROGRAM_OUT)/programs/stdlib/build)" OUT="$(abspath $(PROGRAM_OUT)/programs/stdlib/stdlib.elf)" all
	cd ./programs/blank && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" BUILD_DIR="$(abspath $(PROGRAM_OUT)/programs/blank/build)" STDLIB="$(abspath $(PROGRAM_OUT)/programs/stdlib/stdlib.elf)" all
	cd ./programs/shell && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" BUILD_DIR="$(abspath $(PROGRAM_OUT)/programs/shell/build)" STDLIB="$(abspath $(PROGRAM_OUT)/programs/stdlib/stdlib.elf)" all
	cd ./programs/dmesg && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" BUILD_DIR="$(abspath $(PROGRAM_OUT)/programs/dmesg/build)" STDLIB="$(abspath $(PROGRAM_OUT)/programs/stdlib/stdlib.elf)" all
ifeq ($(PROFILE),test)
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
	cd ./programs/klogtest && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
	cd ./programs/profprobe && $(MAKE) CONFIG_DIR="$(CONFIG_DIR)" all
endif

user_programs_clean:
	cd ./programs/stdlib && $(MAKE) clean
	cd ./programs/blank && $(MAKE) clean
	cd ./programs/shell && $(MAKE) clean
	cd ./programs/dmesg && $(MAKE) clean
ifeq ($(PROFILE),test)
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
	cd ./programs/klogtest && $(MAKE) clean
	cd ./programs/profprobe && $(MAKE) clean
endif

# clean intentionally removes all profiles, not just the selected one; always use
# PROFILE=test (the default) to also clean the shared test program build paths.
# Boot the image headless in QEMU, type a command into the shell and check the output.
smoke: all
	./scripts/smoke.sh

# The smoke test plus every test in scripts/tests/ (each boots the OS in QEMU), TEST_JOBS at a time (as
# many as there are CPUs; TEST_JOBS=1 runs them one after the other). The GRUB ISO is built first when its
# tools are installed: the tests only read bin/ and build/, they never build anything.
TEST_JOBS ?= $(shell nproc 2> /dev/null || echo 1)
test: all
	$(MAKE) PROFILE=release all
	$(MAKE) PROFILE=debug all
	@if ./scripts/check-iso-tools.sh > /dev/null 2>&1; then $(MAKE) --no-print-directory iso; fi
	./scripts/run-tests.sh -j $(TEST_JOBS)

# Debugging (docs/debugging.md). debug: build the debug profile and boot it stopped at the first
# instruction, waiting for gdb on localhost:1234 (gdb-multiarch -x scripts/gdb/rorthox.gdb).
# run: build and boot the debug profile (./qemu.sh). replay-record: boot the debug image and record
# everything until QEMU ends; replay: replay that recording, waiting for gdb.
debug:
	$(MAKE) PROFILE=debug all
	./scripts/debug-qemu.sh

run:
	PROFILE=debug ./qemu.sh

replay-record:
	$(MAKE) PROFILE=debug all
	./scripts/debug-qemu.sh --record

replay:
	./scripts/debug-qemu.sh --replay

# Boot this profile's image under TCG and log every interrupt and exception and each CPU reset to
# $(BUILD)/qemu.log; a triple fault ends QEMU instead of rebooting. Every interrupt and syscall adds a
# register dump, and the shell makes thousands of syscalls a second while it waits for keys: the log
# grows by about 100 MB a second, so stop QEMU soon after the fault.
debug-faults: all
	qemu-system-i386 -accel tcg -m $(QEMU_RAM_MIB) -no-reboot -d int,cpu_reset -D $(BUILD)/qemu.log \
		-drive file=$(BIN)/os.bin,format=raw,index=0,media=disk -serial stdio \
		-debugcon file:$(BUILD)/debugcon.log $(QEMU_FLAGS)

clean: user_programs_clean
	rm -rf out
	rm -rf $(BIN)/boot.bin
	rm -rf $(BIN)/kernel.bin $(BIN)/kernel.debug
	rm -rf $(BIN)/os.bin $(BIN)/rorthox.iso $(BIN)/rorthox.iso.tmp $(BUILD)/iso
	rm -rf ${FILES} $(FILES:.o=.d)
	rm -rf $(BUILD)/kernelfull.o $(BUILD)/kernel.map $(BUILD)/kernel.elf $(BUILD)/kernel.elf.bin $(BUILD)/config $(BUILD)/smoke $(BUILD)/tests $(BUILD)/qemu.log

.PHONY: all iso user_programs user_programs_clean smoke test clean debug run replay-record replay debug-faults

-include $(FILES:.o=.d)
