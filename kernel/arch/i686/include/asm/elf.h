#ifndef _ASM_ELF_H
#define _ASM_ELF_H

// The ELF programs i686 runs: 32-bit, EM_386. The loader refuses every other class and machine.

#include "loader/formats/elf.h"

typedef struct elf32_ehdr Elf_Ehdr;
typedef struct elf32_phdr Elf_Phdr;

#define ELF_CLASS ELFCLASS32
#define ELF_MACHINE EM_386

#endif // !_ASM_ELF_H
