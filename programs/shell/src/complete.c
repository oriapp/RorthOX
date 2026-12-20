#include "complete.h"
#include "rorthox.h"
#include "stdlib.h"
#include "string.h"

// FAT attribute bits as readdir (syscall 24) reports them
#define COMPLETE_ATTRIBUTE_VOLUME_LABEL 0x08
#define COMPLETE_ATTRIBUTE_DIRECTORY 0x10
// A directory path readdir takes, with its NUL, at most.
#define COMPLETE_PATH_SIZE 260
// The longest entry name, a '/' and the NUL.
#define COMPLETE_NAME_SIZE ((int)sizeof(((struct rorthox_dirent *)0)->name) + 1)

// The shell's builtins (shell.c).
static const char *const complete_builtins[] = {"cd", "pwd", "set", "kill"};

// The candidates of one Tab: the typed part they match, how many there are, the first
// SHELL_COMPLETE_LIST_MAX of them and the length of the prefix all of them share.
static const char *complete_prefix;
static int complete_prefix_length;
static int complete_count;
static int complete_common;
static char complete_names[SHELL_COMPLETE_LIST_MAX][COMPLETE_NAME_SIZE];

// Adds <name> (an entry with <attributes>) if it matches. <command>: a file in a PATH directory,
// shown without ".elf" when the rest has no '.' (the shell adds ".elf" only then); directories don't count.
static void complete_add(const char *name, uint32_t attributes, bool command)
{
    char shown[COMPLETE_NAME_SIZE];
    bool directory = attributes & COMPLETE_ATTRIBUTE_DIRECTORY;
    int length = strnlen(name, COMPLETE_NAME_SIZE - 1);
    if (!length || length >= COMPLETE_NAME_SIZE - 1 || (attributes & COMPLETE_ATTRIBUTE_VOLUME_LABEL) ||
        (command && directory) || (name[0] == '.' && (length == 1 || (length == 2 && name[1] == '.'))))
    {
        return;
    }
    strncpy(shown, name, sizeof(shown));
    bool dot = false;
    for (int i = 0; i < length - 4; i++)
    {
        dot = dot || shown[i] == '.';
    }
    if (command && length > 4 && !dot && istrncmp(shown + length - 4, ".elf", 4) == 0)
    {
        length -= 4;
    }
    else if (directory)
    {
        shown[length++] = '/';
    }
    shown[length] = 0;
    if (length < complete_prefix_length || istrncmp(shown, complete_prefix, complete_prefix_length) != 0)
    {
        return;
    }

    int kept = complete_count < SHELL_COMPLETE_LIST_MAX ? complete_count : SHELL_COMPLETE_LIST_MAX;
    for (int i = 0; i < kept; i++)
    {
        if (strlen(complete_names[i]) == length && istrncmp(complete_names[i], shown, length) == 0)
        {
            return;
        }
    }
    if (complete_count == 0)
    {
        complete_common = length;
    }
    else
    {
        int common = 0;
        while (common < complete_common && tolower(complete_names[0][common]) == tolower(shown[common]))
        {
            common++;
        }
        complete_common = common;
    }
    if (complete_count < SHELL_COMPLETE_LIST_MAX)
    {
        strncpy(complete_names[complete_count], shown, COMPLETE_NAME_SIZE);
    }
    complete_count++;
}

// Adds the matching entries of the directory <path>.
static void complete_directory(const char *path, bool command)
{
    struct rorthox_dirent entry;
    uint32_t cursor = 0;
    int next;
    while ((next = rorthox_readdir(path, cursor, &entry)) > 0 && (uint32_t)next > cursor)
    {
        entry.name[sizeof(entry.name) - 1] = 0;
        complete_add(entry.name, entry.attributes, command);
        cursor = next;
    }
}

// Adds the builtins and the files of each ';'-separated PATH entry that match. The shell knows a builtin
// only in its own case, so builtins match case-sensitively.
static void complete_command(void)
{
    for (unsigned int i = 0; i < sizeof(complete_builtins) / sizeof(complete_builtins[0]); i++)
    {
        if (strncmp(complete_builtins[i], complete_prefix, complete_prefix_length) == 0)
        {
            complete_add(complete_builtins[i], 0, false);
        }
    }
    const char *path = getenv("PATH");
    while (path && *path)
    {
        // An entry longer than readdir takes is skipped.
        int length = strnlen_terminator(path, COMPLETE_PATH_SIZE - 1, ';');
        if (length > 0 && (path[length] == ';' || path[length] == 0))
        {
            char dir[COMPLETE_PATH_SIZE];
            strncpy(dir, path, length + 1);
            complete_directory(dir, true);
        }
        while (*path && *path != ';')
        {
            path++;
        }
        if (*path == ';')
        {
            path++;
        }
    }
}

int shell_complete(const char *line, int position, bool list, char *insert, int size)
{
    if (!line || position < 0 || position > strlen(line) || (!list && (!insert || size <= 0)))
    {
        return 0;
    }
    if (insert)
    {
        insert[0] = 0;
    }
    int start = position;
    while (start > 0 && line[start - 1] != ' ')
    {
        start--;
    }
    bool first = true;
    for (int i = 0; i < start; i++)
    {
        first = first && line[i] == ' ';
    }
    int slash = -1;
    for (int i = start; i < position; i++)
    {
        if (line[i] == '/')
        {
            slash = i;
        }
    }

    complete_count = 0;
    complete_common = 0;
    complete_prefix = line + slash + 1;
    complete_prefix_length = position - slash - 1;
    if (slash < 0)
    {
        complete_prefix = line + start;
        complete_prefix_length = position - start;
    }
    if (first && slash < 0)
    {
        complete_command();
    }
    else
    {
        char dir[COMPLETE_PATH_SIZE] = ".";
        if (slash >= 0)
        {
            if (slash + 1 - start >= COMPLETE_PATH_SIZE)
            {
                return 0;
            }
            strncpy(dir, line + start, slash + 2 - start);
        }
        complete_directory(dir, false);
    }

    if (list)
    {
        if (complete_count < 2)
        {
            return 0;
        }
        print("\n");
        for (int i = 0; i < complete_count && i < SHELL_COMPLETE_LIST_MAX; i++)
        {
            print(complete_names[i]);
            print("\n");
        }
        if (complete_count > SHELL_COMPLETE_LIST_MAX)
        {
            print("...\n");
        }
        return 1;
    }

    if (complete_count == 0)
    {
        return 0;
    }
    // Every candidate starts with the typed part, so their common prefix is at least that long.
    const char *name = complete_names[0];
    int end = complete_count == 1 ? strlen(name) : complete_common;
    bool space = complete_count == 1 && name[end - 1] != '/';
    int count = end - complete_prefix_length;
    if (count + space == 0 || count + space >= size)
    {
        return 0;
    }
    strncpy(insert, name + complete_prefix_length, count + 1);
    if (space)
    {
        insert[count] = ' ';
    }
    insert[count + space] = 0;
    return count + space;
}
