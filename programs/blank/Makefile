BUILD_DIR ?= ./build
FILES=$(BUILD_DIR)/blank.o
STDLIB ?= ../stdlib/stdlib.elf
CONFIG_DIR ?= $(abspath ../.$(BUILD_DIR)/config)
INCLUDES= -I ../stdlib/src -I$(CONFIG_DIR)
FLAGS= -g -ffreestanding -falign-jumps -falign-functions -falign-labels -falign-loops -fstrength-reduce -fomit-frame-pointer -finline-functions -Wno-unused-function -fno-builtin -Werror -Wno-unused-label -Wno-cpp -Wno-unused-parameter -nostdlib -nostartfiles -nodefaultlibs -Wall -O0 -Iinc -MMD -MP
all: $(BUILD_DIR)/blank.elf

$(BUILD_DIR)/blank.elf: ${FILES} $(STDLIB) ../linker.ld $(CONFIG_DIR)/rorthox-config.ld
	@mkdir -p $(dir $@)
	i686-elf-gcc -g -Wl,-L,$(CONFIG_DIR) -T ../linker.ld -o $(BUILD_DIR)/blank.elf -ffreestanding -O0 -nostdlib -fpic -g ${FILES} $(STDLIB)

$(BUILD_DIR)/blank.o: ./blank.c
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} -I./ $(FLAGS) -std=gnu99 -c ./blank.c -o $(BUILD_DIR)/blank.o

.PHONY: all clean

clean:
	rm -rf ${FILES} $(FILES:.o=.d)
	rm -rf $(BUILD_DIR)/blank.elf

-include $(FILES:.o=.d)
