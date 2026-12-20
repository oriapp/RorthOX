#include "rorthox.h"
#include "stdlib.h"
#include "string.h"

// A path spawn takes, with its NUL, at most (syscall 39).
#define SPAWN_PATH_SIZE 260

void rorthox_free_command(struct command_argument *command)
{
    while (command)
    {
        struct command_argument *next = command->next;
        rorthox_free(command);
        command = next;
    }
}

int rorthox_command_word_count(const char *command)
{
    int count = 0;
    if (!command)
    {
        return 0;
    }

    while (*command)
    {
        if (*command == ' ')
        {
            command++;
            continue;
        }
        if (++count > RORTHOX_MAX_COMMAND_ARGUMENTS)
        {
            return count;
        }
        while (*command && *command != ' ')
        {
            command++;
        }
    }
    return count;
}

struct command_argument *rorthox_parse_command(const char *command, int max)
{
    struct command_argument *root_command = 0;
    char scommand[1025];
    if (!command || max >= (int) sizeof(scommand))
    {
        return 0;
    }

    strncpy(scommand, command, sizeof(scommand));
    if (rorthox_command_word_count(scommand) > RORTHOX_MAX_COMMAND_ARGUMENTS)
    {
        return 0;
    }
    char *token = strtok(scommand, " ");
    if (!token)
    {
        goto out;
    }

    root_command = rorthox_malloc(sizeof(struct command_argument));
    if (!root_command)
    {
        goto out;
    }

    strncpy(root_command->argument, token, sizeof(root_command->argument));
    root_command->next = 0;

    struct command_argument *current = root_command;
    token = strtok(NULL, " ");
    while (token != 0)
    {
        struct command_argument *new_command = rorthox_malloc(sizeof(struct command_argument));
        if (!new_command)
        {
            rorthox_free_command(root_command);
            return 0;
        }

        strncpy(new_command->argument, token, sizeof(new_command->argument));
        new_command->next = 0x00;
        current->next = new_command;
        current = new_command;
        token = strtok(NULL, " "); // next token
    }

out:
    return root_command;
}

int rorthox_getkeyblock(void)
{
    // Syscall 33 sleeps until a key comes and never returns 0: no polling loop here.
    return rorthox_getkey_wait();
}

static bool rorthox_history_valid(const struct rorthox_history *history)
{
    return history && history->count >= 0 && history->count <= RORTHOX_HISTORY_ENTRIES &&
           history->head >= 0 && history->head < RORTHOX_HISTORY_ENTRIES;
}

// The entry back steps before the next one (1 = the newest, count = the oldest).
static const char *rorthox_history_entry(const struct rorthox_history *history, int back)
{
    int index = (history->head - back + RORTHOX_HISTORY_ENTRIES) % RORTHOX_HISTORY_ENTRIES;
    return history->entries[index];
}

void rorthox_history_add(struct rorthox_history *history, const char *line)
{
    if (!rorthox_history_valid(history) || !line || !line[0])
    {
        return;
    }
    if (history->count > 0 &&
        strncmp(rorthox_history_entry(history, 1), line, RORTHOX_HISTORY_LINE_SIZE - 1) == 0)
    {
        return;
    }

    strncpy(history->entries[history->head], line, RORTHOX_HISTORY_LINE_SIZE);
    history->head = (history->head + 1) % RORTHOX_HISTORY_ENTRIES;
    if (history->count < RORTHOX_HISTORY_ENTRIES)
    {
        history->count++;
    }
}

// Puts text (cut to capacity) in place of the line: rewrites it from the line's start, blanks
// the cells the old line used past the new one and leaves the cursor at the new line's end.
static void rorthox_readline_replace(char *out, int capacity, const char *text, int *length,
                                     int *position, bool output_while_typing)
{
    int new_length = strnlen(text, capacity);
    for (int i = 0; i < new_length; i++)
    {
        out[i] = text[i];
    }
    out[new_length] = 0;

    if (output_while_typing)
    {
        if (*position > 0)
            rorthox_terminal_move_cursor(-*position);
        for (int i = 0; i < new_length; i++)
            rorthox_putchar(out[i]);
        int blanks = *length - new_length;
        if (blanks > 0)
        {
            for (int i = 0; i < blanks; i++)
                rorthox_putchar(' ');
            rorthox_terminal_move_cursor(-blanks);
        }
    }
    *length = new_length;
    *position = new_length;
}

// Puts the <count> bytes of text in at the cursor (the caller checked they fit) and leaves the
// cursor after them.
static void rorthox_readline_insert(char *out, const char *text, int count, int *length,
                                    int *position, bool output_while_typing)
{
    for (int i = *length; i >= *position; i--)
    {
        out[i + count] = out[i];
    }
    for (int i = 0; i < count; i++)
    {
        out[*position + i] = text[i];
    }
    *length += count;
    if (output_while_typing)
    {
        for (int i = *position; i < *length; i++)
            rorthox_putchar(out[i]);
    }
    *position += count;
    if (output_while_typing && *position < *length)
    {
        rorthox_terminal_move_cursor(*position - *length);
    }
}

// Tab with a completer: its text goes in at the cursor if all of it fits. With echo, a Tab right
// after one that added nothing (*listable) lets it list its candidates, then the prompt and the
// line are shown again with the cursor where it was.
static void rorthox_readline_complete(char *out, int capacity, const struct rorthox_readline *options,
                                      int *length, int *position, bool output_while_typing,
                                      bool *listable)
{
    if (*listable && output_while_typing)
    {
        *listable = false;
        if (*position < *length)
            rorthox_terminal_move_cursor(*length - *position);
        if (options->complete(out, *position, true, NULL, 0) > 0)
        {
            for (const char *p = options->prompt; p && *p; p++)
                rorthox_putchar(*p);
            for (int i = 0; i < *length; i++)
                rorthox_putchar(out[i]);
        }
        if (*position < *length)
            rorthox_terminal_move_cursor(*position - *length);
        return;
    }

    // The longest name a directory entry has, a '/' or a space after it, and the NUL.
    char text[258];
    int count = options->complete(out, *position, false, text, sizeof(text));
    if (count <= 0 || count >= (int)sizeof(text) || count > capacity - *length)
    {
        *listable = count == 0;
        return;
    }
    rorthox_readline_insert(out, text, count, length, position, output_while_typing);
}

void rorthox_terminal_readline(char *out, int max, bool output_while_typing)
{
    rorthox_terminal_readline_history(out, max, output_while_typing, NULL);
}

void rorthox_terminal_readline_history(char *out, int max, bool output_while_typing,
                                       const struct rorthox_readline *options)
{
    if (!out || max <= 0)
    {
        return;
    }
    struct rorthox_history *history = options ? options->history : NULL;
    if (!rorthox_history_valid(history))
    {
        history = NULL;
    }
    bool complete = options && options->complete;

    int length = 0;
    int position = 0;
    int capacity = max - 1;
    if (output_while_typing && capacity > RORTHOX_READLINE_ECHO_LIMIT)
    {
        capacity = RORTHOX_READLINE_ECHO_LIMIT;
    }
    if (history && capacity > RORTHOX_HISTORY_LINE_SIZE - 1)
    {
        capacity = RORTHOX_HISTORY_LINE_SIZE - 1;
    }
    out[0] = 0;
    if (capacity == 0)
    {
        return;
    }

    // The line typed before the first Up, and how many entries back the shown line is (0 = it).
    char draft[RORTHOX_HISTORY_LINE_SIZE];
    int back = 0;
    // The last key was a Tab that added nothing: the next Tab lists.
    bool listable = false;
    while (true)
    {
        int key = rorthox_getkeyblock();
        if (key == 13)
        {
            break;
        }
        if (key == RORTHOX_READLINE_CTRL_C)
        {
            // The line is dropped: ^C after it shows where it ended, and the caller gets nothing
            if (output_while_typing)
            {
                if (position < length)
                    rorthox_terminal_move_cursor(length - position);
                rorthox_putchar('^');
                rorthox_putchar('C');
            }
            out[0] = 0;
            length = 0;
            position = 0;
            break;
        }
        // Other control codes (Ctrl+letter) are no text; Ctrl+I, Ctrl+H and Ctrl+M come as Tab,
        // Backspace and CR and act as those
        if (key < 0x20 && key != '\t' && key != 0x08)
        {
            continue;
        }
        if (complete && key == '\t')
        {
            rorthox_readline_complete(out, capacity, options, &length, &position, output_while_typing,
                                      &listable);
            continue;
        }
        listable = false;

        if (history && (key == RORTHOX_KEY_UP || key == RORTHOX_KEY_DOWN))
        {
            int next_back = back + (key == RORTHOX_KEY_UP ? 1 : -1);
            if (next_back < 0 || next_back > history->count)
                continue;
            if (back == 0)
                strncpy(draft, out, sizeof(draft));
            back = next_back;
            const char *text = back ? rorthox_history_entry(history, back) : draft;
            rorthox_readline_replace(out, capacity, text, &length, &position, output_while_typing);
            continue;
        }

        int next_position = position;
        switch (key)
        {
        case RORTHOX_KEY_LEFT:
            if (position > 0)
                next_position--;
            break;
        case RORTHOX_KEY_RIGHT:
            if (position < length)
                next_position++;
            break;
        case RORTHOX_KEY_HOME:
            next_position = 0;
            break;
        case RORTHOX_KEY_END:
            next_position = length;
            break;
        default:
            break;
        }
        if (next_position != position)
        {
            if (output_while_typing)
            {
                rorthox_terminal_move_cursor(next_position - position);
            }
            position = next_position;
        }

        if (key == 0x08 || key == RORTHOX_KEY_DELETE)
        {
            if (key == 0x08)
            {
                if (position == 0)
                    continue;
                if (output_while_typing)
                    rorthox_terminal_move_cursor(-1);
                position--;
            }
            if (position == length)
                continue;

            for (int i = position; i < length; i++)
            {
                out[i] = out[i + 1];
            }
            length--;
            if (output_while_typing)
            {
                for (int i = position; i < length; i++)
                    rorthox_putchar(out[i]);
                rorthox_putchar(' ');
                rorthox_terminal_move_cursor(position - length - 1);
            }
            continue;
        }

        // LF is not a single-cell key; unsupported special keys are not text. Only a recalled
        // line can already fill the buffer.
        if (key <= 0 || key > 255 || key == '\n' || length >= capacity)
        {
            continue;
        }
        char c = (char)key;
        rorthox_readline_insert(out, &c, 1, &length, &position, output_while_typing);
        if (length == capacity)
        {
            break;
        }
    }

    if (output_while_typing && position < length)
    {
        rorthox_terminal_move_cursor(length - position);
    }
}

int rorthox_system_run(const char *command)
{
    if (!command)
    {
        return -1;
    }

    char buf[1024];
    strncpy(buf, command, sizeof(buf));
    if (rorthox_command_word_count(buf) > RORTHOX_MAX_COMMAND_ARGUMENTS)
    {
        return -1;
    }
    struct command_argument *root_command_argument = rorthox_parse_command(buf, sizeof(buf));
    if (!root_command_argument)
    {
        return -1;
    }

    int res = rorthox_system(root_command_argument);
    rorthox_free_command(root_command_argument);
    return res;
}
int rorthox_argument_block(const char *const *words, char *out, unsigned int size)
{
    if (!words || !out)
    {
        return -EINVARG;
    }
    if (size > RORTHOX_ARGUMENT_BLOCK_SIZE)
    {
        size = RORTHOX_ARGUMENT_BLOCK_SIZE;
    }

    unsigned int length = 0;
    int count = 0;
    for (; words[count]; count++)
    {
        unsigned int n = strnlen(words[count], RORTHOX_COMMAND_ARGUMENT_SIZE);
        if (count >= RORTHOX_MAX_COMMAND_ARGUMENTS || n == 0 || n >= RORTHOX_COMMAND_ARGUMENT_SIZE ||
            n + 1 > size - length)
        {
            return -EINVARG;
        }
        for (unsigned int i = 0; i <= n; i++)
        {
            out[length + i] = words[count][i];
        }
        length += n + 1;
    }
    return count ? (int)length : -EINVARG;
}

// Spawns the program's own environment with it.
static int rorthox_spawn_path(const char *path, const void *argv, unsigned int argv_len, unsigned int flags)
{
    unsigned int env_len;
    const char *env = rorthox_environment(&env_len);
    return rorthox_spawn(path, argv, argv_len, env, env_len, flags);
}

// Spawns <entry_length> (> 0) bytes of <entry>, a '/' unless the entry ends in one, <name> and <suffix>.
static int rorthox_spawn_in(const char *entry, int entry_length, const char *name, const char *suffix,
                            const void *argv, unsigned int argv_len, unsigned int flags)
{
    char path[SPAWN_PATH_SIZE];
    int slash = entry[entry_length - 1] != '/';
    int name_length = strlen(name);
    // A path that can't fit is one spawn would refuse too: it stops the search.
    if (entry_length + slash + name_length + strlen(suffix) >= (int)sizeof(path))
    {
        return -EINVARG;
    }
    for (int i = 0; i < entry_length; i++)
    {
        path[i] = entry[i];
    }
    path[entry_length] = '/';
    strcpy(path + entry_length + slash, name);
    strcpy(path + entry_length + slash + name_length, suffix);
    return rorthox_spawn_path(path, argv, argv_len, flags);
}

int rorthox_find_and_spawn(const char *name, const void *argv, unsigned int argv_len, unsigned int flags)
{
    if (!name || !name[0])
    {
        return -EINVARG;
    }
    bool has_dot = false;
    for (const char *p = name; *p; p++)
    {
        if (*p == '/' || *p == ':')
        {
            return rorthox_spawn_path(name, argv, argv_len, flags);
        }
        has_dot |= *p == '.';
    }

    const char *entry = getenv("PATH");
    while (entry && *entry)
    {
        const char *end = entry;
        while (*end && *end != ';')
        {
            end++;
        }
        // Empty entries (";;", a ';' at either end) are skipped.
        if (end > entry)
        {
            int res = rorthox_spawn_in(entry, end - entry, name, "", argv, argv_len, flags);
            if (res == -ENOENT && !has_dot)
            {
                res = rorthox_spawn_in(entry, end - entry, name, ".elf", argv, argv_len, flags);
            }
            if (res != -ENOENT)
            {
                return res;
            }
        }
        entry = *end ? end + 1 : end;
    }
    return -ENOENT;
}

int rorthox_spawn_line(const char *const *words, bool background, int *pid)
{
    if (!words || !words[0] || !pid)
    {
        return -EINVARG;
    }
    char block[RORTHOX_ARGUMENT_BLOCK_SIZE];
    int length = rorthox_argument_block(words, block, sizeof(block));
    if (length < 0)
    {
        return length;
    }
    int res = rorthox_find_and_spawn(words[0], block, length, background ? RORTHOX_SPAWN_BACKGROUND : 0);
    if (res < 0)
    {
        return res;
    }
    *pid = res;
    return 0;
}
