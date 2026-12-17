// The boot command line parser. It takes nothing from the rest of the kernel, so the host check
// (scripts/tests/host/boot-args.c) builds this file as it is.
#include "boot/args.h"
#include "include/kernel/klog.h"

int boot_args_copy(char *dst, size_t size, const char *src)
{
    size_t i = 0;
    unsigned char c;

    if (size == 0)
    {
        return 1;
    }
    // Copy at most size - 1 bytes, then look at one more to see whether the line ends there.
    while (i < size - 1)
    {
        c = (unsigned char)src[i];
        if (c < 0x20 || c > 0x7E)
        {
            break;
        }
        dst[i] = (char)c;
        i++;
    }
    c = (unsigned char)src[i];
    if (c == '\0')
    {
        dst[i] = '\0';
        return 0;
    }
    // Cut. Unless the next byte is a space, the last word may go on past the cut (loglevel=3x
    // cut after the 3), so it goes.
    if (c != ' ')
    {
        while (i > 0 && dst[i - 1] != ' ')
        {
            i--;
        }
    }
    dst[i] = '\0';
    return 1;
}

// Does the word of len bytes at word equal the NUL-terminated text?
static int boot_args_word_is(const char *word, size_t len, const char *text)
{
    size_t i;

    for (i = 0; i < len; i++)
    {
        if (text[i] != word[i])
        {
            return 0;
        }
    }
    return text[len] == '\0';
}

// The level a loglevel= value names, or -1.
static int boot_args_level(const char *value, size_t len)
{
    static const char *const names[] = {"err", "warn", "info", "debug"};
    static const char *const numbers[] = {"0", "1", "2", "3"};
    int level;

    for (level = KLOG_ERR; level <= KLOG_DEBUG; level++)
    {
        if (boot_args_word_is(value, len, names[level]) || boot_args_word_is(value, len, numbers[level]))
        {
            return level;
        }
    }
    return -1;
}

void boot_args_parse(const char *cmdline, struct boot_args *args)
{
    static const char key[] = "loglevel=";
    const size_t key_len = sizeof(key) - 1;
    static const char strace_key[] = "strace=";
    const size_t strace_key_len = sizeof(strace_key) - 1;
    const char *p = cmdline;
    const char *word;
    size_t len;
    size_t i;
    int level;

    args->loglevel = -1;
    args->bad_loglevel = 0;
    args->initcall_debug = 0;
    args->strace[0] = '\0';
    args->bad_strace = 0;
    while (*p)
    {
        while (*p == ' ')
        {
            p++;
        }
        word = p;
        while (*p && *p != ' ')
        {
            p++;
        }
        len = (size_t)(p - word);
        if (boot_args_word_is(word, len, "initcall_debug"))
        {
            args->initcall_debug = 1;
            continue;
        }
        // strace=<program>: the last one that fits wins; strace= alone names nothing.
        if (len >= strace_key_len && boot_args_word_is(word, strace_key_len, strace_key))
        {
            if (len - strace_key_len >= BOOT_ARGS_STRACE_SIZE)
            {
                args->bad_strace++;
                continue;
            }
            for (i = 0; i < len - strace_key_len; i++)
            {
                args->strace[i] = word[strace_key_len + i];
            }
            args->strace[i] = '\0';
            continue;
        }
        if (len < key_len || !boot_args_word_is(word, key_len, key))
        {
            continue;
        }
        level = boot_args_level(word + key_len, len - key_len);
        if (level < 0)
        {
            args->bad_loglevel++;
        }
        else
        {
            args->loglevel = level;
        }
    }
}
