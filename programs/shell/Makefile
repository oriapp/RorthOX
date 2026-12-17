BUILD_DIR ?= ./build
FILES=$(BUILD_DIR)/shell.o
STDLIB ?= ../stdlib/stdlib.elf
CONFIG_DIR ?= $(abspath ../.$(BUILD_DIR)/config)
INCLUDES= -I ../stdlib/src -I$(CONFIG_DIR)
FLAGS= -g -ffreestanding -falign-jumps -falign-functions -falign-labels -falign-loops -fstrength-reduce -fomit-frame-pointer -finline-functions -Wno-unused-function -fno-builtin -Werror -Wno-unused-label -Wno-cpp -Wno-unused-parameter -nostdlib -nostartfiles -nodefaultlibs -Wall -O0 -Iinc -MMD -MP
all: $(BUILD_DIR)/shell.elf

$(BUILD_DIR)/shell.elf: ${FILES} $(STDLIB) ../linker.ld $(CONFIG_DIR)/rorthox-config.ld
	@mkdir -p $(dir $@)
	i686-elf-gcc -g -Wl,-L,$(CONFIG_DIR) -T ../linker.ld -o $(BUILD_DIR)/shell.elf -ffreestanding -O0 -nostdlib -fpic -g ${FILES} $(STDLIB)

$(BUILD_DIR)/shell.o: ./src/shell.c $(CONFIG_DIR)/rorthox-config.h
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} -I./ $(FLAGS) -std=gnu99 -c ./src/shell.c -o $(BUILD_DIR)/shell.o

.PHONY: all clean

clean:
	rm -rf ${FILES} $(FILES:.o=.d)
	rm -rf $(BUILD_DIR)/shell.elf

-include $(FILES:.o=.d)
