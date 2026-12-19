/*
 * The program's environment (docs/processes.md "Environment"). The start code reads the block the
 * kernel keeps for the process (syscall get_environment) into a buffer of the program's own; getenv
 * reads that copy and setenv and unsetenv change it, never the kernel's. rorthox_environment hands
 * it on whole. The check is this library's own, written apart from the kernel's
 * (kernel/task/environment.c): the host check runs both on the same cases.
 */
#include <stdbool.h>
#include "rorthox.h"
#include "stdlib.h"
#include "../../../include/rorthox/environment.h"

static char environment[RORTHOX_ENVIRONMENT_SIZE];
static unsigned int environment_length;
// setenv and unsetenv build the new block here, so a name or value that points into the old one stays readable.
static char scratch[RORTHOX_ENVIRONMENT_SIZE];

// The length of s, counting at most max characters (max when it is longer).
static unsigned int env_length(const char *s, unsigned int max)
{
    unsigned int n = 0;
    while (n < max && s[n])
    {
        n++;
    }
    return n;
}

static bool env_name_ok(const char *name, unsigned int n)
{
    if (n < 1 || n > RORTHOX_ENVIRONMENT_NAME_MAX)
    {
        return false;
    }
    for (unsigned int i = 0; i < n; i++)
    {
        char c = name[i];
        bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        bool digit = c >= '0' && c <= '9';
        if (!letter && (i == 0 || !digit))
        {
            return false;
        }
    }
    return true;
}

static bool env_value_ok(const char *value, unsigned int n)
{
    if (n > RORTHOX_ENVIRONMENT_VALUE_MAX)
    {
        return false;
    }
    for (unsigned int i = 0; i < n; i++)
    {
        if ((unsigned char)value[i] < ' ' || (unsigned char)value[i] > '~')
        {
            return false;
        }
    }
    return true;
}

// The offset of the entry for the n-character <name> among the entries of block[0..length), or -1.
static int env_find(const char *block, unsigned int length, const char *name, unsigned int n)
{
    unsigned int at = 0;
    while (at < length)
    {
        unsigned int i = 0;
        while (i < n && block[at + i] == name[i])
        {
            i++;
        }
        if (i == n && block[at + n] == '=')
        {
            return (int)at;
        }
        while (block[at])
        {
            at++;
        }
        at++;
    }
    return -1;
}

int rorthox_environment_check(const char *block, unsigned int length)
{
    if (length == 0)
    {
        return 0;
    }
    if (!block || length > RORTHOX_ENVIRONMENT_SIZE || block[length - 1] != 0)
    {
        return -EINVARG;
    }
    unsigned int count = 0;
    for (unsigned int at = 0; at < length;)
    {
        unsigned int end = at;
        unsigned int equals = at;
        bool found = false;
        while (block[end])
        {
            if (!found && block[end] == '=')
            {
                found = true;
                equals = end;
            }
            end++;
        }
        // An entry needs a '=' after a name of at least one character.
        if (!found || !env_name_ok(block + at, equals - at) || !env_value_ok(block + equals + 1, end - equals - 1))
        {
            return -EINVARG;
        }
        if (++count > RORTHOX_ENVIRONMENT_ENTRIES || env_find(block, at, block + at, equals - at) >= 0)
        {
            return -EINVARG;
        }
        at = end + 1;
    }
    return 0;
}

// Copies every entry but the one for <name> into scratch; returns the bytes copied, *count the entries.
static unsigned int env_copy_without(const char *name, unsigned int n, unsigned int *count)
{
    unsigned int out = 0;
    *count = 0;
    for (unsigned int at = 0; at < environment_length;)
    {
        unsigned int end = at;
        while (environment[end])
        {
            end++;
        }
        if (env_find(environment + at, end + 1 - at, name, n) != 0)
        {
            for (unsigned int i = at; i <= end; i++)
            {
                scratch[out++] = environment[i];
            }
            (*count)++;
        }
        at = end + 1;
    }
    return out;
}

static void env_take_scratch(unsigned int length)
{
    for (unsigned int i = 0; i < length; i++)
    {
        environment[i] = scratch[i];
    }
    environment_length = length;
}

void rorthox_environment_load(void)
{
    int res = rorthox_get_environment(environment, sizeof(environment));
    environment_length = 0;
    if (res > 0 && rorthox_environment_check(environment, (unsigned int)res) == 0)
    {
        environment_length = (unsigned int)res;
    }
}

const char *rorthox_environment(unsigned int *length)
{
    if (length)
    {
        *length = environment_length;
    }
    return environment;
}

char *getenv(const char *name)
{
    if (!name)
    {
        return NULL;
    }
    unsigned int n = env_length(name, RORTHOX_ENVIRONMENT_NAME_MAX + 1);
    if (!env_name_ok(name, n))
    {
        return NULL;
    }
    int at = env_find(environment, environment_length, name, n);
    return at < 0 ? NULL : environment + at + n + 1;
}

int setenv(const char *name, const char *value)
{
    if (!name || !value)
    {
        return -EINVARG;
    }
    unsigned int n = env_length(name, RORTHOX_ENVIRONMENT_NAME_MAX + 1);
    unsigned int v = env_length(value, RORTHOX_ENVIRONMENT_VALUE_MAX + 1);
    if (!env_name_ok(name, n) || !env_value_ok(value, v))
    {
        return -EINVARG;
    }
    unsigned int count;
    unsigned int out = env_copy_without(name, n, &count);
    if (count >= RORTHOX_ENVIRONMENT_ENTRIES || out + n + v + 2 > RORTHOX_ENVIRONMENT_SIZE)
    {
        return -ENOMEM;
    }
    for (unsigned int i = 0; i < n; i++)
    {
        scratch[out++] = name[i];
    }
    scratch[out++] = '=';
    for (unsigned int i = 0; i < v; i++)
    {
        scratch[out++] = value[i];
    }
    scratch[out++] = 0;
    env_take_scratch(out);
    return 0;
}

int unsetenv(const char *name)
{
    if (!name)
    {
        return -EINVARG;
    }
    unsigned int n = env_length(name, RORTHOX_ENVIRONMENT_NAME_MAX + 1);
    if (!env_name_ok(name, n))
    {
        return -EINVARG;
    }
    unsigned int count;
    env_take_scratch(env_copy_without(name, n, &count));
    return 0;
}
