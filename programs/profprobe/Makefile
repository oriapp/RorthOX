FILES=./build/profprobe.o
CONFIG_DIR ?= $(abspath ../../build/config)
INCLUDES= -I ../stdlib/src -I$(CONFIG_DIR)
FLAGS= -g -ffreestanding -falign-jumps -falign-functions -falign-labels -falign-loops -fstrength-reduce -fomit-frame-pointer -finline-functions -Wno-unused-function -fno-builtin -Werror -Wno-unused-label -Wno-cpp -Wno-unused-parameter -nostdlib -nostartfiles -nodefaultlibs -Wall -O0 -Iinc -MMD -MP
all: ./build/profprobe.elf

./build/profprobe.elf: ${FILES} ../stdlib/stdlib.elf ../linker.ld $(CONFIG_DIR)/rorthox-config.ld
	i686-elf-gcc -g -Wl,-L,$(CONFIG_DIR) -T ../linker.ld -o ./build/profprobe.elf -ffreestanding -O0 -nostdlib -fpic -g ${FILES} ../stdlib/stdlib.elf

./build/profprobe.o: ./profprobe.c $(CONFIG_DIR)/rorthox-config.h
	@mkdir -p ./build
	i686-elf-gcc ${INCLUDES} -I./ $(FLAGS) -std=gnu99 -c ./profprobe.c -o ./build/profprobe.o

.PHONY: all clean

clean:
	rm -rf ${FILES} $(FILES:.o=.d)
	rm -rf ./build/profprobe.elf

-include $(FILES:.o=.d)
