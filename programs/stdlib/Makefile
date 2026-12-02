BUILD_DIR ?= ./build
OUT ?= ./stdlib.elf
FILES=$(BUILD_DIR)/start.asm.o $(BUILD_DIR)/rorthox.asm.o $(BUILD_DIR)/rorthox.o $(BUILD_DIR)/stdlib.o $(BUILD_DIR)/stdio.o $(BUILD_DIR)/string.o $(BUILD_DIR)/memory.o $(BUILD_DIR)/start.o $(BUILD_DIR)/tap.o
CONFIG_DIR ?= $(abspath ../.$(BUILD_DIR)/config)
INCLUDES= -I ./src -I$(CONFIG_DIR)
FLAGS= -g -ffreestanding -falign-jumps -falign-functions -falign-labels -falign-loops -fstrength-reduce -fomit-frame-pointer -finline-functions -Wno-unused-function -fno-builtin -Werror -Wno-unused-label -Wno-cpp -Wno-unused-parameter -nostdlib -nostartfiles -nodefaultlibs -Wall -O0 -Iinc -MMD -MP
all: $(OUT)

$(OUT): ${FILES}
	@mkdir -p $(dir $@)
	i686-elf-ld -m elf_i386 -relocatable ${FILES} -o $(OUT)

$(BUILD_DIR)/start.asm.o: ./src/start.asm
	@mkdir -p $(dir $@)
	nasm -f elf ./src/start.asm -o $(BUILD_DIR)/start.asm.o

$(BUILD_DIR)/rorthox.asm.o: $(CONFIG_DIR)/rorthox-syscalls.asm $(CONFIG_DIR)/rorthox-config.inc
	@mkdir -p $(dir $@)
	nasm -f elf -I$(CONFIG_DIR)/ $(CONFIG_DIR)/rorthox-syscalls.asm -o $(BUILD_DIR)/rorthox.asm.o

$(BUILD_DIR)/rorthox.o: ./src/rorthox.c
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} ${FLAGS} -std=gnu99 -c ./src/rorthox.c -o $(BUILD_DIR)/rorthox.o

$(BUILD_DIR)/stdlib.o: ./src/stdlib.c
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} ${FLAGS} -std=gnu99 -c ./src/stdlib.c -o $(BUILD_DIR)/stdlib.o

$(BUILD_DIR)/stdio.o: ./src/stdio.c
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} ${FLAGS} -std=gnu99 -c ./src/stdio.c -o $(BUILD_DIR)/stdio.o

$(BUILD_DIR)/string.o: ./src/string.c
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} ${FLAGS} -std=gnu99 -c ./src/string.c -o $(BUILD_DIR)/string.o

$(BUILD_DIR)/memory.o: ./src/memory.c
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} ${FLAGS} -std=gnu99 -c ./src/memory.c -o $(BUILD_DIR)/memory.o

$(BUILD_DIR)/start.o: ./src/start.c
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} ${FLAGS} -std=gnu99 -c ./src/start.c -o $(BUILD_DIR)/start.o

$(BUILD_DIR)/tap.o: ./src/tap.c
	@mkdir -p $(dir $@)
	i686-elf-gcc ${INCLUDES} ${FLAGS} -std=gnu99 -c ./src/tap.c -o $(BUILD_DIR)/tap.o

.PHONY: all clean

clean:
	rm -rf ${FILES} $(FILES:.o=.d)
	rm -rf ./stdlib.elf

-include $(FILES:.o=.d)
