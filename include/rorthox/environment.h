#ifndef RORTHOX_ENVIRONMENT_H
#define RORTHOX_ENVIRONMENT_H

// A process's environment (syscall get_environment, docs/processes.md "Environment"): at most
// RORTHOX_ENVIRONMENT_SIZE bytes (config.mk) holding 0 to RORTHOX_ENVIRONMENT_ENTRIES entries,
// each "NAME=VALUE" and its NUL, with no bytes after the last NUL. NAME is 1 to
// RORTHOX_ENVIRONMENT_NAME_MAX characters of [A-Za-z_][A-Za-z0-9_]* and appears once; VALUE is 0 to
// RORTHOX_ENVIRONMENT_VALUE_MAX printable ASCII characters (0x20-0x7E).
#define RORTHOX_ENVIRONMENT_ENTRIES 32
#define RORTHOX_ENVIRONMENT_NAME_MAX 31
#define RORTHOX_ENVIRONMENT_VALUE_MAX 1023

#endif
