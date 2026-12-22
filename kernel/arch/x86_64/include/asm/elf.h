#ifndef _ASM_ELF_H
#define _ASM_ELF_H

// The ELF programs x86-64 runs: 64-bit, EM_X86_64. The loader refuses every other class and
// machine, so 32-bit programs never run here.

#include "loader/formats/elf.h"

typedef struct elf64_ehdr Elf_Ehdr;
typedef struct elf64_phdr Elf_Phdr;

#define ELF_CLASS ELFCLASS64
#define ELF_MACHINE EM_X86_64

#endif // !_ASM_ELF_H
