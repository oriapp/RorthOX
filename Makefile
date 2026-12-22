srctree := .
.DEFAULT_GOAL := all
include config.mk
include scripts/Kbuild.include
# The tree's own build (bin/, build/, programs/*/build and out/<profile>/) is for one architecture:
# the ARCH of the first build after make clean, kept in build/config/arch (a tree built before
# that file existed is i686). Another ARCH builds into out/<ARCH>/<profile>/; make test tests the tree's.
TREE_ARCH := $(or $(shell cat build/config/arch 2> /dev/null),$(if $(wildcard build/config/rorthox-config.h),i686))
ARCH ?= $(or $(TREE_ARCH),i686)
ifneq ($(filter-out i686 x86_64,$(ARCH))$(words $(ARCH)),1)
$(error unsupported ARCH $(ARCH); use i686 or x86_64)
endif
TREE_ARCH := $(or $(TREE_ARCH),$(ARCH))
include kernel/arch/$(ARCH)/Makefile
include kernel/arch/$(ARCH)/config.mk

# Profile selection and derived paths must not be supplied as make overrides.
$(foreach key,PROFILES PROFILE_INDEX SYSCALL_OPTIONS BUILD BIN PROGRAM_OUT OPT_LEVEL TREE_ARCH ARCH_OUT,$(if $(filter command line environment override,$(origin $(key))),$(error $(key) is derived by the Makefile)))
# CONFIG_SITE is a standard tool environment variable, not a Kconfig symbol.
$(foreach key,$(filter-out CONFIG_SITE CONFIG_SHELL,$(filter CONFIG_%,$(.VARIABLES))),$(if $(filter command line environment environment override,$(origin $(key))),$(error $(key) must be set by Kconfig, not on the command line or in the environment)))

PROFILE ?= test
ifneq ($(filter test smoke analyze fuzz,$(MAKECMDGOALS)),)
ifneq ($(PROFILE),test)
$(error make test, make smoke, make analyze and make fuzz require PROFILE=test)
endif
endif
ifneq ($(words $(PROFILE)),1)
$(error unknown PROFILE $(PROFILE); use debug, test or release)
endif
ifneq ($(filter $(PROFILE),debug test release),$(PROFILE))
$(error unknown PROFILE $(PROFILE); use debug, test or release)
endif
ARCH_OUT := $(if $(filter $(TREE_ARCH),$(ARCH)),,out/$(ARCH)/$(PROFILE)/)
ifneq ($(ARCH_OUT),)
ifneq ($(filter test smoke debug run replay-record replay,$(MAKECMDGOALS)),)
$(error this tree's tests and debug boots are for ARCH=$(TREE_ARCH); use $(ARCH) in a tree of its own)
endif
endif
BUILD := $(or $(ARCH_OUT),$(if $(filter test,$(PROFILE)),,out/$(PROFILE)/))build
BIN := $(or $(ARCH_OUT),$(if $(filter test,$(PROFILE)),,out/$(PROFILE)/))bin
PROFILE_SWITCHES := CONFIG_DEBUGCON CONFIG_TEST_HOOKS CONFIG_SERIAL CONFIG_KLOG_DEBUG CONFIG_HEAP_CHECKS
KCONFIG_SOURCES := Kconfig kernel/Kconfig kernel/arch/$(ARCH)/Kconfig kernel/arch/x86/Kconfig kernel/klog/Kconfig kernel/memory/heap/Kconfig kernel/Kconfig.debug
ifneq ($(strip $(filter-out clean help abi-lock menuconfig olddefconfig defconfig savedefconfig,$(MAKECMDGOALS)))$(if $(MAKECMDGOALS),,all),)
ifeq ($(shell PYTHONPATH="$(PYTHONPATH)" python3 -c 'import kconfiglib; assert kconfiglib.VERSION[0] == 14' 2>/dev/null && echo yes),)
$(error kconfiglib 14.x required; install python3-kconfiglib (or unpack the Ubuntu package and export PYTHONPATH))
endif
include $(BUILD)/config/auto.conf
endif
$(BUILD)/config/auto.conf $(BUILD)/config/autoconf.h &: configs/$(PROFILE)_defconfig $(KCONFIG_SOURCES) scripts/kconfig.py $(wildcard $(BUILD)/.config)
	@ARCH=$(ARCH) python3 scripts/kconfig.py sync --build $(BUILD) --profile $(PROFILE)

.PHONY: menuconfig olddefconfig defconfig savedefconfig
menuconfig:
	@mkdir -p $(BUILD)
	@ARCH=$(ARCH) KCONFIG_CONFIG=$(abspath $(BUILD)/.config) srctree=. python3 -m menuconfig
	@ARCH=$(ARCH) python3 scripts/kconfig.py sync --build $(BUILD) --profile $(PROFILE)
olddefconfig:
	@ARCH=$(ARCH) python3 scripts/kconfig.py sync --build $(BUILD) --profile $(PROFILE)
defconfig:
	@rm -f $(BUILD)/.config
	@ARCH=$(ARCH) python3 scripts/kconfig.py sync --build $(BUILD) --profile $(PROFILE)
savedefconfig:
	@ARCH=$(ARCH) python3 scripts/kconfig.py savedefconfig --build $(BUILD) --profile $(PROFILE)

# Config values must come from config.mk, not untracked make command-line overrides.
GEN_CONFIG_KEYS := RESERVED_SECTORS SECTORS_PER_FAT SECTORS_PER_CLUSTER ROOT_DIR_ENTRIES TOTAL_SECTORS SECTOR_SIZE KERNEL_LOAD_ADDRESS KERNEL_VIRTUAL_BASE KERNEL_BOOT_STACK_TOP KERNEL_BOOT_STACK_SIZE KERNEL_TSS_STACK_TOP KERNEL_TSS_STACK_SIZE BOOT_MEMORY_MAP_ADDRESS BOOT_MEMORY_MAP_ENTRIES PROGRAM_LOAD_ADDRESS PROGRAM_LOAD_LIMIT USER_STACK_TOP USER_STACK_SIZE KERNEL_CODE_SELECTOR KERNEL_DATA_SELECTOR USER_CODE_SELECTOR USER_DATA_SELECTOR TSS_SELECTOR SYSCALL_VECTOR PIC_MASTER_VECTOR_BASE PIC_SLAVE_VECTOR_BASE TOTAL_INTERRUPTS KEY_UP KEY_DOWN KEY_LEFT KEY_RIGHT KEY_HOME KEY_END KEY_INSERT KEY_DELETE KEY_PAGE_UP KEY_PAGE_DOWN IMAGE_DATE_EPOCH COMMAND_ARGUMENT_SIZE MAX_COMMAND_ARGUMENTS PROCESS_HEAP_LIMIT_BYTES ELF_FILE_LIMIT_BYTES PROGRAM_SEARCH_PATHS ENVIRONMENT_SIZE DEFAULT_PATH RORTHOX_NAME RORTHOX_VERSION QEMU_RAM_MIB DEBUG_EXIT_PORT SERIAL_PORT
$(foreach key,$(GEN_CONFIG_KEYS),$(if $(filter command line environment override,$(origin $(key))),$(error $(key) must be set in config.mk, not on the command line)))

define read_kbuild
$(eval obj-y :=)
$(eval head-y :=)
$(eval ccflags-y :=)
$(eval include $(srctree)/kernel/$(1)Kbuild)
$(eval KBUILD_OBJECTS += $(addprefix $(BUILD)/$(1),$(head-y) $(filter-out %/,$(obj-y))))
$(foreach obj,$(head-y) $(filter-out %/,$(obj-y)),$(eval KBUILD_OBJ_FLAGS_$(BUILD)/$(1)$(obj) := $(ccflags-y))$(eval KBUILD_OBJ_CFLAGS_$(BUILD)/$(1)$(obj) := $(CFLAGS_$(obj))))
$(foreach obj,$(head-y) $(filter-out %/,$(obj-y)),$(eval undefine CFLAGS_$(obj)))
$(foreach sub,$(filter %/,$(obj-y)),$(call read_kbuild,$(1)$(sub)))
endef
$(call read_kbuild,)
# Preserve the original i686 link order while sources move into architecture directories.
# New objects still follow the old ones; remove this list when an architecture-specific layout is selected.
KBUILD_I686_LINK_ORDER := $(BUILD)/arch/i686/kernel.asm.o \
	$(BUILD)/kernel.o \
	$(BUILD)/init.o \
	$(BUILD)/arch/i686/sys.o \
	$(BUILD)/panic.o \
	$(BUILD)/arch/i686/panic.o \
	$(BUILD)/arch/x86/pit.o \
	$(BUILD)/arch/i686/sys.asm.o \
	$(BUILD)/arch/i686/fpu.o \
	$(BUILD)/arch/i686/fpu.asm.o \
	$(BUILD)/arch/i686/syscall.o \
	$(BUILD)/arch/x86/tty.o \
	$(BUILD)/arch/x86/console.o \
	$(BUILD)/arch/x86/serial.o \
	$(BUILD)/arch/i686/stack_protector.o \
	$(BUILD)/arch/i686/idt/idt.asm.o \
	$(BUILD)/interrupt/interrupt.o \
	$(BUILD)/arch/i686/idt/idt.o \
	$(BUILD)/arch/x86/idt/pic.o \
	$(BUILD)/memory/memmap.o \
	$(BUILD)/memory/memory.o \
	$(BUILD)/arch/x86/io/io.asm.o \
	$(BUILD)/loader/formats/elfloader.o \
	$(BUILD)/loader/formats/elf.o \
	$(BUILD)/arch/i686/gdt/gdt.o \
	$(BUILD)/arch/i686/gdt/gdt.asm.o \
	$(BUILD)/memory/heap/heap.o \
	$(BUILD)/memory/heap/kheap.o \
	$(BUILD)/arch/i686/memory/paging/paging.o \
	$(BUILD)/arch/i686/memory/paging/paging.asm.o \
	$(BUILD)/isr80h/isr80h.o \
	$(BUILD)/isr80h/heap.o \
	$(BUILD)/isr80h/io.o \
	$(BUILD)/isr80h/process.o \
	$(BUILD)/isr80h/file.o \
	$(BUILD)/isr80h/fs.o \
	$(BUILD)/isr80h/misc.o \
	$(BUILD)/isr80h/klog.o \
	$(BUILD)/isr80h/pledge.o \
	$(BUILD)/isr80h/debug.o \
	$(BUILD)/isr80h/trace.o \
	$(BUILD)/keyboard/keyboard.o \
	$(BUILD)/keyboard/classic.o \
	$(BUILD)/disk/disk.o \
	$(BUILD)/disk/streamer.o \
	$(BUILD)/task/process.o \
	$(BUILD)/task/task.o \
	$(BUILD)/arch/i686/task/task.asm.o \
	$(BUILD)/task/kstack.o \
	$(BUILD)/arch/i686/task/tss.o \
	$(BUILD)/arch/i686/task/tss.asm.o \
	$(BUILD)/task/environment.o \
	$(BUILD)/task/args.o \
	$(BUILD)/fs/pparser.o \
	$(BUILD)/fs/path.o \
	$(BUILD)/fs/file.o \
	$(BUILD)/fs/fat/fat16.o \
	$(BUILD)/fs/fat/vfat.o \
	$(BUILD)/string/string.o \
	$(BUILD)/klog/klog.o \
	$(BUILD)/klog/protocol.o \
	$(BUILD)/klog/errname.o \
	$(BUILD)/time/rtc/rtc.o \
	$(BUILD)/boot/args.o \
	$(BUILD)/boot/bootmem.o \
	$(BUILD)/boot/cmdline.o
# Other architectures link in Kbuild order (head-y first).
FILES = $(if $(filter i686,$(ARCH)),$(filter $(KBUILD_OBJECTS),$(KBUILD_I686_LINK_ORDER)) $(filter-out $(KBUILD_I686_LINK_ORDER),$(KBUILD_OBJECTS)),$(KBUILD_OBJECTS))
INCLUDES = -I./kernel -I./kernel/arch/$(ARCH) -I./kernel/arch/$(ARCH)/task -I./kernel/arch/x86 -I./kernel/arch/$(ARCH)/include -I./include -I$(BUILD)/config
# The kernel and the programs share these two lists (scripts/Makefile.prog). docs/build.md#warnings
# says why -Wno-unused-parameter stays.
OPT_LEVEL := $(if $(filter y,$(CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE)),2,$(if $(filter y,$(CONFIG_CC_OPTIMIZE_FOR_SIZE)),s,0))
KBUILD_COMMON_CFLAGS = -g -ffreestanding -falign-jumps -falign-functions -falign-labels -falign-loops -fstrength-reduce -finline-functions -fno-builtin -fno-strict-aliasing -nostdlib -nostartfiles -nodefaultlibs -O$(OPT_LEVEL) -Iinc -MMD -MP
KBUILD_WARN_CFLAGS = -Wall -Wextra -Werror -Wno-unused-parameter -Wshadow -Wstrict-prototypes -Wold-style-definition -Wmissing-prototypes -Wpointer-arith -Wundef -Wredundant-decls -Wformat=2
# Every kernel frame stays well under a kernel stack's 4 KiB canary band (TASK_KERNEL_STACK_BAND,
# kernel/task/task.h), so an overflowing frame can't step over the band without writing it.
FLAGS = $(KBUILD_COMMON_CFLAGS) -fno-omit-frame-pointer $(KBUILD_WARN_CFLAGS) -Wframe-larger-than=3072
# Kernel only: programs and host checks build without the stack protector.
KBUILD_STACKPROTECTOR_CFLAGS = $(if $(filter y,$(CONFIG_STACKPROTECTOR_STRONG)),-fstack-protector-strong $(ARCH_STACKPROTECTOR_CFLAGS))
KBUILD_CFLAGS = $(FLAGS) $(ARCH_CFLAGS) $(KBUILD_STACKPROTECTOR_CFLAGS) -fdebug-prefix-map=$(abspath $(srctree))=. $(KCFLAGS)
# -Os can shrink-wrap fat16 frames, so backtraces may skip its direct caller.
KBUILD_OBJ_CFLAGS_$(BUILD)/fs/fat/fat16.o += -Os

# The boot sector occupies the first reserved sector.
KERNEL_SECTORS := $(shell echo $$(($(RESERVED_SECTORS) - 1)))
FAT1_SECTOR := $(RESERVED_SECTORS)
FAT2_SECTOR := $(shell echo $$(($(RESERVED_SECTORS) + $(SECTORS_PER_FAT))))
ROOT_SECTOR := $(shell echo $$(($(RESERVED_SECTORS) + 2 * $(SECTORS_PER_FAT))))

PROGRAM_OUT := $(or $(ARCH_OUT:%/=%),$(if $(filter test,$(PROFILE)),.,out/$(PROFILE)))
GEN_CONFIG_DIR := $(abspath $(BUILD)/config)
comma := ,
# A syscall table row's profile is all, none or a Kconfig bool option. The generator gets every
# bool option of auto.conf (any other profile is an error) and the ones this build turns on.
SYSCALL_OPTIONS = --options '$(shell sed -n 's/^CONFIG_\([A-Z0-9_]*\) := [yn]$$/\1/p' $(BUILD)/config/auto.conf | paste -sd, -)' \
	--enabled '$(shell sed -n 's/^CONFIG_\([A-Z0-9_]*\) := y$$/\1/p' $(BUILD)/config/auto.conf | paste -sd, -)'
GEN_CONFIG_H := $(BUILD)/config/rorthox-config.h
GEN_CONFIG_INC := $(BUILD)/config/rorthox-config.inc
GEN_CONFIG_LD := $(BUILD)/config/rorthox-config.ld
GEN_CONFIG_ENV := $(BUILD)/config/rorthox-config.env
include scripts/Makefile.prog

# Each rule writes one file in $(BUILD)/config, one value per line.
$(BUILD)/config/syscalls.stamp: include/rorthox/syscalls.tbl include/rorthox/abi.lock scripts/gen-syscalls.py scripts/syscall_table.py scripts/abi_lock.py config.mk Makefile $(BUILD)/config/auto.conf
	@mkdir -p $(BUILD)/config
	@python3 scripts/gen-syscalls.py --table $< --out $(BUILD)/config --arch $(ARCH) $(SYSCALL_OPTIONS)
	@touch $@

$(BUILD)/config/errors.stamp: include/rorthox/errors.tbl include/rorthox/abi.lock scripts/gen-errors.py scripts/abi_lock.py
	@mkdir -p $(BUILD)/config
	@python3 scripts/gen-errors.py --table $< --out $(BUILD)/config
	@touch $@

.PHONY: syscall-docs error-docs abi-lock
syscall-docs: $(BUILD)/config/syscalls.stamp
	@python3 scripts/gen-syscalls.py --table include/rorthox/syscalls.tbl --out $(BUILD)/config --arch $(ARCH) $(SYSCALL_OPTIONS) --docs docs/syscalls.md

# status.h and docs/errors.md are tracked: only this target writes them.
error-docs: $(BUILD)/config/errors.stamp
	@python3 scripts/gen-errors.py --table include/rorthox/errors.tbl --out $(BUILD)/config --status include/rorthox/status.h --docs docs/errors.md

abi-lock:
	@python3 scripts/abi_lock.py --table include/rorthox/syscalls.tbl --errors include/rorthox/errors.tbl --lock include/rorthox/abi.lock --update-lock

$(GEN_CONFIG_H): config.mk kernel/arch/$(ARCH)/config.mk Makefile $(BUILD)/config/autoconf.h $(BUILD)/config/syscalls.stamp $(BUILD)/config/errors.stamp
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
		'#define RORTHOX_KERNEL_BOOT_STACK_SIZE $(KERNEL_BOOT_STACK_SIZE)' \
		'#define RORTHOX_OPT_LEVEL "$(OPT_LEVEL)"' \
		'#define RORTHOX_KERNEL_LOAD_ADDRESS $(KERNEL_LOAD_ADDRESS)' \
		'#define RORTHOX_KERNEL_VIRTUAL_BASE $(KERNEL_VIRTUAL_BASE)' \
		'#define RORTHOX_BOOT_MEMORY_MAP_ADDRESS $(BOOT_MEMORY_MAP_ADDRESS)' \
		'#define RORTHOX_BOOT_MEMORY_MAP_ENTRIES $(BOOT_MEMORY_MAP_ENTRIES)' \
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
		'#include "autoconf.h"' \
		'#define KLOG_CONSOLE_LEVEL $(CONFIG_KLOG_CONSOLE_LEVEL)' \
		$(foreach key,$(KEY_CONFIG_KEYS),'#define RORTHOX_$(key) $(strip $($(key)))') \
		'#define RORTHOX_COMMAND_ARGUMENT_SIZE $(COMMAND_ARGUMENT_SIZE)' \
		'#define RORTHOX_MAX_COMMAND_ARGUMENTS $(strip $(MAX_COMMAND_ARGUMENTS))' \
		'#define PROCESS_HEAP_LIMIT_BYTES $(strip $(PROCESS_HEAP_LIMIT_BYTES))' \
		'#define ELF_FILE_LIMIT_BYTES $(strip $(ELF_FILE_LIMIT_BYTES))' \
		'#define RORTHOX_PROGRAM_SEARCH_PATHS $(foreach path,$(strip $(PROGRAM_SEARCH_PATHS)),"$(path)",)' \
		'#define RORTHOX_ENVIRONMENT_SIZE $(strip $(ENVIRONMENT_SIZE))' \
		'#define RORTHOX_DEFAULT_PATH "$(strip $(DEFAULT_PATH))"' \
		'#define RORTHOX_NAME "$(RORTHOX_NAME)"' \
		'#define RORTHOX_VERSION "$(RORTHOX_VERSION)"' \
		'#endif' > $@.tmp
	@mv $@.tmp $@

$(GEN_CONFIG_INC): config.mk kernel/arch/$(ARCH)/config.mk Makefile $(BUILD)/config/auto.conf $(BUILD)/config/syscalls.stamp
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
		'%define KERNEL_VIRTUAL_BASE $(KERNEL_VIRTUAL_BASE)' \
		'%define KERNEL_BOOT_STACK_TOP $(KERNEL_BOOT_STACK_TOP)' \
		'%define KERNEL_BOOT_STACK_SIZE $(KERNEL_BOOT_STACK_SIZE)' \
		'%define BOOT_MEMORY_MAP_ADDRESS $(BOOT_MEMORY_MAP_ADDRESS)' \
		'%define BOOT_MEMORY_MAP_ENTRIES $(BOOT_MEMORY_MAP_ENTRIES)' \
		'%define RORTHOX_OPT_LEVEL "$(OPT_LEVEL)"' \
		'%define KERNEL_CODE_SELECTOR $(KERNEL_CODE_SELECTOR)' \
		'%define KERNEL_DATA_SELECTOR $(KERNEL_DATA_SELECTOR)' \
		'%define USER_DATA_SELECTOR $(USER_DATA_SELECTOR)' \
		'%define USER_CODE_SELECTOR $(USER_CODE_SELECTOR)' \
		'%define SYSCALL_VECTOR $(SYSCALL_VECTOR)' \
		'%include "rorthox-syscalls.inc"' \
		'%define PIC_MASTER_VECTOR_BASE $(PIC_MASTER_VECTOR_BASE)' \
		'%define PIC_SLAVE_VECTOR_BASE $(PIC_SLAVE_VECTOR_BASE)' \
		'%define TOTAL_INTERRUPTS $(TOTAL_INTERRUPTS)' \
		$(foreach key,$(PROFILE_SWITCHES),'%define $(key) $(if $(filter y,$($(key))),1,0)') \
		'%define RORTHOX_PROFILE "$(PROFILE)"' \
		'%define KLOG_CONSOLE_LEVEL $(CONFIG_KLOG_CONSOLE_LEVEL)' > $@.tmp
	@mv $@.tmp $@

$(GEN_CONFIG_LD): config.mk kernel/arch/$(ARCH)/config.mk Makefile
	@mkdir -p $(BUILD)/config
	@printf '%s\n' \
		'KERNEL_LOAD_ADDRESS = $(KERNEL_LOAD_ADDRESS);' \
		'KERNEL_VIRTUAL_BASE = $(KERNEL_VIRTUAL_BASE);' \
		'KERNEL_BOOT_STACK_TOP = $(KERNEL_BOOT_STACK_TOP);' \
		'KERNEL_BOOT_STACK_SIZE = $(KERNEL_BOOT_STACK_SIZE);' \
		'PROGRAM_LOAD_ADDRESS = $(PROGRAM_LOAD_ADDRESS);' > $@.tmp
	@mv $@.tmp $@

$(GEN_CONFIG_ENV): config.mk kernel/arch/$(ARCH)/Makefile Makefile $(BUILD)/config/auto.conf
	@mkdir -p $(BUILD)/config
	@printf '%s\n' \
		'RORTHOX_NAME="$(RORTHOX_NAME)"' \
		'RORTHOX_VERSION="$(RORTHOX_VERSION)"' \
		'RORTHOX_ARCH=$(ARCH)' \
		'QEMU_SYSTEM=$(QEMU_SYSTEM)' \
		'QEMU_CPU_DEFAULT=$(QEMU_CPU_DEFAULT)' \
		'QEMU_RAM_MIB=$(QEMU_RAM_MIB)' \
		'IMAGE_DATE_EPOCH=$(IMAGE_DATE_EPOCH)' \
		'DEBUG_EXIT_PORT=$(DEBUG_EXIT_PORT)' \
		'RORTHOX_PROFILE=$(PROFILE)' \
		'RORTHOX_OPT_LEVEL=$(OPT_LEVEL)' \
		'KLOG_CONSOLE_LEVEL=$(CONFIG_KLOG_CONSOLE_LEVEL)' \
		$(foreach key,$(PROFILE_SWITCHES),'$(key)=$(if $(filter y,$($(key))),1,0)') \
		'PROCESS_HEAP_LIMIT_BYTES=$(strip $(PROCESS_HEAP_LIMIT_BYTES))' \
		'ELF_FILE_LIMIT_BYTES=$(strip $(ELF_FILE_LIMIT_BYTES))' \
		'PIC_MASTER_VECTOR_BASE=$(PIC_MASTER_VECTOR_BASE)' \
		'PIC_SLAVE_VECTOR_BASE=$(PIC_SLAVE_VECTOR_BASE)' > $@.tmp
	@mv $@.tmp $@

NUMERIC_CONFIG_KEYS := $(filter-out RORTHOX_NAME RORTHOX_VERSION PROGRAM_SEARCH_PATHS DEFAULT_PATH,$(GEN_CONFIG_KEYS))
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

ELF_ADDRESS_KEYS := PROGRAM_LOAD_ADDRESS PROGRAM_LOAD_LIMIT KERNEL_TSS_STACK_TOP KERNEL_TSS_STACK_SIZE KERNEL_BOOT_STACK_TOP KERNEL_BOOT_STACK_SIZE USER_STACK_TOP USER_STACK_SIZE
ifneq ($(shell for n in $(foreach key,$(ELF_ADDRESS_KEYS),$(strip $($(key)))); do \
	[ $${#n} -le 10 ] || exit 1; \
	[ $$((n)) -le 4294967295 ] && [ $$((n % 4096)) -eq 0 ] || exit 1; \
	done; echo valid),valid)
$(error ELF window and stack boundaries must be page-aligned 32-bit values)
endif

ifneq ($(shell [ $$(( $(strip $(KERNEL_BOOT_STACK_SIZE)) )) -gt 0 ] && \
	[ $$(( $(strip $(KERNEL_BOOT_STACK_SIZE)) )) -le $$(( $(strip $(KERNEL_BOOT_STACK_TOP)) )) ] && \
	[ $$(( $(strip $(KERNEL_TSS_STACK_SIZE)) )) -gt 0 ] && \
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

ifneq ($(shell n='$(strip $(ENVIRONMENT_SIZE))'; [ $${#n} -le 10 ] && [ $$((n)) -le 4096 ] && echo valid),valid)
$(error ENVIRONMENT_SIZE must be at most 4096)
endif
# The PATH of the first programs' environment: directories "<digit>:/..." separated by ';', with no
# space and no character that needs quoting in C or the shell. "PATH=", the value and a NUL must fit
# ENVIRONMENT_SIZE, and the value 1023 bytes (the longest value an environment entry may have).
ifneq ($(shell value=$(call shell_quote,$(strip $(DEFAULT_PATH))); \
	printf '%s\n' "$$value" | LC_ALL=C grep -Eqx '[0-9]:/[A-Za-z0-9._/~-]*(;[0-9]:/[A-Za-z0-9._/~-]*)*' || exit 1; \
	[ $${#value} -le 1023 ] && [ $$(( $${#value} + 6 )) -le $$(( $(strip $(ENVIRONMENT_SIZE)) )) ] && echo valid),valid)
$(error DEFAULT_PATH must be directories "<digit>:/..." separated by ';', with no spaces, and PATH=<DEFAULT_PATH> with its NUL must fit ENVIRONMENT_SIZE)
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
# The heap is sized from the memory map at boot; make only checks 32-bit page sizes.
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
 [ "$$r" -ge 2 ] && [ "$$r" -le 65535 ] && \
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
# The boot sector reads the kernel area (RESERVED_SECTORS - 1 sectors, in commands of at most
# 255) to KERNEL_LOAD_ADDRESS; it must end below the boot stack.
ifneq ($(shell r='$(strip $(RESERVED_SECTORS))'; a='$(strip $(KERNEL_LOAD_ADDRESS))'; \
 t='$(strip $(KERNEL_BOOT_STACK_TOP))'; z='$(strip $(KERNEL_BOOT_STACK_SIZE))'; s='$(strip $(SECTOR_SIZE))'; \
 for n in "$$r" "$$a" "$$t" "$$z" "$$s"; do [ $${#n} -le 10 ] || exit 1; done; \
 r=$$((r)); a=$$((a)); t=$$((t)); z=$$((z)); s=$$((s)); \
 [ "$$r" -ge 2 ] && [ "$$r" -le 65535 ] && \
 [ $$((a + (r - 1) * s)) -le $$((t - z)) ] && echo valid),valid)
$(error RESERVED_SECTORS must be at most 65535 (BPB field), and the kernel area KERNEL_LOAD_ADDRESS + (RESERVED_SECTORS - 1) * SECTOR_SIZE must end at or below KERNEL_BOOT_STACK_TOP - KERNEL_BOOT_STACK_SIZE)
endif
# Identity values are emitted into C strings and shell assignments.
ifneq ($(shell printf '%s\n' '$(RORTHOX_NAME)' '$(RORTHOX_VERSION)' | LC_ALL=C grep -Ec '^[A-Za-z0-9][A-Za-z0-9._-]*$$'),2)
$(error RORTHOX_NAME and RORTHOX_VERSION must use ASCII letters, digits, dots, underscores or hyphens)
endif


$(filter-out %.asm.o,$(FILES)): | $(GEN_CONFIG_H)
# NASM -MD omits %include files, so retain a normal dependency for shared asm values.
$(filter %.asm.o,$(FILES)): $(GEN_CONFIG_INC) $(BUILD)/config/syscalls.stamp
all: $(BIN)/os.bin $(BIN)/kernel.debug $(BUILD)/compile_commands.json $(GEN_CONFIG_ENV) $(if $(ARCH_OUT),,build/config/arch)
build/config/arch:
	@mkdir -p $(@D)
	@echo $(ARCH) > $@
# Write the tree's arch before the first config file in build/config, so a partial first build counts too.
$(BUILD)/config/auto.conf $(GEN_CONFIG_H) $(GEN_CONFIG_INC) $(GEN_CONFIG_LD) $(GEN_CONFIG_ENV) $(BUILD)/config/syscalls.stamp: | $(if $(ARCH_OUT),,build/config/arch)
$(BIN):
	@mkdir -p $@
$(FILES): | $(BIN)
# Keep the ATA disk image and GRUB ISO in sync; the raw build needs no GRUB tools.
iso: all $(BIN)/rorthox.iso

.PHONY: iso_tools
iso_tools:
	@./scripts/check-iso-tools.sh

$(BIN)/rorthox.iso: $(BIN)/kernel.bin ./kernel/arch/x86/boot/grub.cfg.in config.mk Makefile | iso_tools
	rm -rf $(BUILD)/iso
	mkdir -p $(BUILD)/iso/boot/grub
	cp $(BIN)/kernel.bin $(BUILD)/iso/boot/kernel.bin
	sed 's/@RORTHOX_NAME@/$(RORTHOX_NAME)/g' ./kernel/arch/x86/boot/grub.cfg.in > $(BUILD)/iso/boot/grub/grub.cfg
	grub-file --is-x86-multiboot $(BIN)/kernel.bin
	rm -f $@.tmp
	@if ! grub-mkrescue -d /usr/lib/grub/i386-pc -o $@.tmp $(BUILD)/iso; then rm -f $@.tmp; exit 1; fi
	mv $@.tmp $@

# Hash the built files; on a no-op build the image retains files written at runtime.
.PHONY: image_files_check
image_files_check: $(PROGRAM_TARGETS)

$(BUILD)/config/image-files.sha256: image_files_check
	@mkdir -p $(BUILD)/config
	@sha256sum $(IMAGE_FILES) $(IMAGE_BIN_FILES) > $@.tmp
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
	# mtools applies the local time zone when converting SOURCE_DATE_EPOCH to FAT dates.
	TZ=UTC SOURCE_DATE_EPOCH=$${SOURCE_DATE_EPOCH:-$(IMAGE_DATE_EPOCH)} mcopy -i $@ $(IMAGE_FILES) ::
	TZ=UTC SOURCE_DATE_EPOCH=$${SOURCE_DATE_EPOCH:-$(IMAGE_DATE_EPOCH)} mmd -i $@ ::bin
	@if [ -n "$(strip $(IMAGE_BIN_FILES))" ]; then \
		TZ=UTC SOURCE_DATE_EPOCH=$${SOURCE_DATE_EPOCH:-$(IMAGE_DATE_EPOCH)} mcopy -i $@ $(IMAGE_BIN_FILES) ::bin/; \
	fi
	# The shipped programs are read-only, so the file syscalls can't overwrite them.
	mattrib -i $@ +r $(addprefix ::,$(notdir $(IMAGE_FILES)))
	@if [ -n "$(strip $(IMAGE_BIN_FILES))" ]; then \
		mattrib -i $@ +r $(addprefix ::bin/,$(notdir $(IMAGE_BIN_FILES))); \
	fi
	# The directory too, so nothing can be added, renamed or removed in it.
	mattrib -i $@ +r ::bin
	mdir -i $@ ::

cmd_cc = $(CROSS_COMPILE)gcc $(INCLUDES) $(KBUILD_OBJ_FLAGS_$@) $(KBUILD_CFLAGS) $(KBUILD_OBJ_CFLAGS_$@) -std=gnu99 -c $(srctree)/kernel/$*.c -o $@
quiet_cmd_cc = CC      $(patsubst $(BUILD)/%,%,$@)
$(BUILD)/%.o: $(srctree)/kernel/%.c FORCE | $(GEN_CONFIG_H)
	@mkdir -p $(dir $@)
	$(call if_changed_dep,cc)
cmd_as = nasm $(ARCH_AFLAGS) -g -I$(BUILD)/config/ -MD $(@:.o=.d) -MP $(srctree)/kernel/$*.asm -o $@
quiet_cmd_as = AS      $(patsubst $(BUILD)/%,%,$@)
$(BUILD)/%.asm.o: $(srctree)/kernel/%.asm FORCE
	@mkdir -p $(dir $@)
	$(call if_changed_dep,as)
cmd_elf = set -e; OBJDUMP=$(CROSS_COMPILE)objdump FPU_OBJECT=$(BUILD)/arch/$(ARCH)/fpu.asm.o python3 scripts/check-kernel-fpu.py $(FILES); $(CROSS_COMPILE)ld -g -relocatable $(FILES) -o $(BUILD)/kernelfull.o; $(CROSS_COMPILE)gcc $(KBUILD_CFLAGS) -Wl,-Map,$(BUILD)/kernel.map -Wl,-L,$(GEN_CONFIG_DIR) -T ./kernel/arch/$(ARCH)/linker.ld -o $@ -ffreestanding -nostdlib $(BUILD)/kernelfull.o; OBJDUMP=$(CROSS_COMPILE)objdump python3 scripts/check-kernel-sections.py $@ || { rm -f $@; exit 1; }
quiet_cmd_elf = LD      $@
$(BUILD)/kernel.elf: $(FILES) ./kernel/arch/$(ARCH)/linker.ld $(GEN_CONFIG_LD) config.mk scripts/check-kernel-fpu.py scripts/check-kernel-sections.py FORCE
	$(call if_changed,elf)
cmd_kernel = set -e; $(CROSS_COMPILE)objcopy -O binary $< $@.tmp; size=$$(wc -c < $@.tmp); max=$$(($(KERNEL_SECTORS) * $(SECTOR_SIZE))); if [ $$size -gt $$max ]; then echo "error: kernel.bin is $$size bytes but the bootloader loads only $$max ($(KERNEL_SECTORS) sectors)"; rm -f $@.tmp $@; exit 1; fi; mv $@.tmp $@; echo "kernel.bin: $$size of $$max bytes"
quiet_cmd_kernel = OBJCOPY $@
$(BIN)/kernel.bin: $(BUILD)/kernel.elf FORCE | $(BIN)
	$(call if_changed,kernel)
cmd_debug = $(CROSS_COMPILE)objcopy --only-keep-debug $< $@
quiet_cmd_debug = OBJCOPY $@
$(BIN)/kernel.debug: $(BUILD)/kernel.elf FORCE
	$(call if_changed,debug)
cmd_boot = nasm -f bin -I$(BUILD)/config/ ./kernel/arch/x86/boot/boot.asm -o $@
quiet_cmd_boot = AS      $@
$(BIN)/boot.bin: ./kernel/arch/x86/boot/boot.asm $(GEN_CONFIG_INC) FORCE | $(BIN)
	$(call if_changed,boot)
$(BUILD)/compile_commands.json: $(FILES) $(PROG_C_OBJECTS) scripts/gen-compile-commands.py FORCE
	@python3 scripts/gen-compile-commands.py $@.tmp $(filter-out %.asm.o,$(FILES)) $(PROG_C_OBJECTS)
	@if ! cmp -s $@.tmp $@; then mv $@.tmp $@; else rm $@.tmp; fi
.PHONY: help
help:
	@printf '%s\n' 'Targets: all iso test smoke analyze fuzz clean help menuconfig defconfig olddefconfig savedefconfig syscall-docs error-docs abi-lock debug run' 'Options: PROFILE=test|debug|release V=1 ARCH=i686|x86_64 KCFLAGS=<flags> TEST_JOBS=<jobs> FUZZ_TARGET=fat|elf|path|ps2|rtc|resolve|environment|argv|memmap FUZZ_SECONDS=<seconds>'

user_programs: $(PROGRAM_TARGETS) $(GEN_CONFIG_ENV)
user_programs_clean:
	@for dir in $(sort $(PROGRAM_BUILD_DIRS) $(wildcard $(PROG_ROOT)programs/*/build)) $(STDLIB_DIR); do \
		if [ -d "$$dir" ]; then \
			find "$$dir" -mindepth 1 -maxdepth 1 ! -name .keep -exec rm -rf -- {} +; \
		fi; \
	done
	rm -f $(STDLIB_TARGET)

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

# cppcheck and clang-tidy over build/compile_commands.json (docs/testing.md); also one of the tests.
analyze: all
	./scripts/tests/static-analysis.sh

# Fuzz one parser with libFuzzer (docs/development.md): FUZZ_TARGET fat (the FAT driver), elf, path, ps2 (the keyboard driver), rtc (the CMOS clock reader)
# resolve (the current-directory resolver), environment (the environment block checks), argv (spawn's argument block parser) or memmap
# (the memory map readers), for
# FUZZ_SECONDS. Needs clang-18 with libFuzzer. Findings are written to build/fuzz/artifacts/<target>/.
FUZZ_TARGET ?= fat
FUZZ_SECONDS ?= 60
fuzz: all
	./scripts/fuzz.sh run $(FUZZ_TARGET) $(FUZZ_SECONDS)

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
# grows by about 100 MB a second, so stop QEMU soon after the fault. The CPU model is the tests' default
# (QEMU_CPU_DEFAULT), so ARCH=x86_64 boots the same long-mode CPU the tests do.
debug-faults: all
	$(QEMU_SYSTEM) -accel tcg -cpu $(QEMU_CPU_DEFAULT) -m $(QEMU_RAM_MIB) -no-reboot -d int,cpu_reset -D $(BUILD)/qemu.log \
		-drive file=$(BIN)/os.bin,format=raw,index=0,media=disk -serial stdio \
		-debugcon file:$(BUILD)/debugcon.log $(QEMU_FLAGS)

clean: user_programs_clean
	rm -rf out
	rm -rf $(BIN)/boot.bin
	rm -rf $(BIN)/kernel.bin $(BIN)/kernel.debug
	rm -rf $(BIN)/os.bin $(BIN)/rorthox.iso $(BIN)/rorthox.iso.tmp $(BUILD)/iso
	rm -rf $(FILES) $(FILES:.o=.d) $(BUILD)/arch
	@if [ -d $(BUILD) ]; then find $(BUILD) -type f \( -name '*.o' -o -name '*.d' \) -delete; fi
	@for dir in build bin; do if [ -d "$$dir" ]; then find "$$dir" -type f \( -name ".*.cmd" -o -name "*.d" \) -delete; fi; done
	rm -rf $(BUILD)/compile_commands.json $(BUILD)/kernelfull.o $(BUILD)/kernel.map $(BUILD)/kernel.elf $(BUILD)/kernel.elf.bin $(BUILD)/config $(BUILD)/smoke $(BUILD)/tests $(BUILD)/fuzz $(BUILD)/qemu.log

.PHONY: all iso user_programs user_programs_clean smoke test analyze fuzz clean debug run replay-record replay debug-faults

-include $(FILES:.o=.d) $(PROG_OBJECTS:.o=.d)
-include $(foreach target,$(FILES) $(BIN)/kernel.bin $(BIN)/boot.bin $(BUILD)/kernel.elf $(BIN)/kernel.debug $(PROG_OBJECTS) $(PROGRAM_TARGETS) $(STDLIB_TARGET),$(dir $(target)).$(notdir $(target)).cmd)
