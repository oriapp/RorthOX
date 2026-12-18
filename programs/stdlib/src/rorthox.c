#include "rorthox.h"
#include "string.h"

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

void rorthox_terminal_readline(char *out, int max, bool output_while_typing)
{
    rorthox_terminal_readline_history(out, max, output_while_typing, NULL);
}

void rorthox_terminal_readline_history(char *out, int max, bool output_while_typing,
                                       struct rorthox_history *history)
{
    if (!out || max <= 0)
    {
        return;
    }
    if (!rorthox_history_valid(history))
    {
        history = NULL;
    }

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
    while (true)
    {
        int key = rorthox_getkeyblock();
        if (key == 13)
        {
            break;
        }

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
        for (int i = length; i > position; i--)
        {
            out[i] = out[i - 1];
        }
        out[position] = (char)key;
        length++;
        out[length] = 0;
        if (output_while_typing)
        {
            for (int i = position; i < length; i++)
                rorthox_putchar(out[i]);
        }
        position++;
        if (output_while_typing && position < length)
        {
            rorthox_terminal_move_cursor(position - length);
        }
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