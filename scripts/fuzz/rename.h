/*
 * Included first in every fuzz build (-include, scripts/fuzz.sh). The kernel defines functions the C library
 * has too (fopen, fread, memcpy, snprintf, ...). In a binary with libFuzzer and the sanitizers that is
 * not harmless: their runtime calls the library's versions (it writes the crash and corpus files with
 * fopen/fwrite/fclose), and the kernel's definitions would take their place. The kernel's functions
 * (and the user library's getenv, setenv and unsetenv) get another name here, in the kernel sources,
 * the host stand-ins and the harnesses alike, so the runtimes keep the C library.
 */
#ifndef FUZZ_RENAME_H
#define FUZZ_RENAME_H

#define atoi rorthox_atoi
#define fclose rorthox_fclose
#define fopen rorthox_fopen
#define fread rorthox_fread
#define fseek rorthox_fseek
#define fstat rorthox_fstat
#define getenv rorthox_getenv
#define isdigit rorthox_isdigit
#define memcmp rorthox_memcmp
#define memcpy rorthox_memcpy
#define memset rorthox_memset
#define setenv rorthox_setenv
#define snprintf rorthox_snprintf
#define strchr rorthox_strchr
#define strcpy rorthox_strcpy
#define strlen rorthox_strlen
#define strncmp rorthox_strncmp
#define strncpy rorthox_strncpy
#define strnlen rorthox_strnlen
#define strstr rorthox_strstr
#define tolower rorthox_tolower
#define unsetenv rorthox_unsetenv
#define vsnprintf rorthox_vsnprintf

#endif
