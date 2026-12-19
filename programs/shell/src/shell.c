#include "shell.h"
#include "rorthox-config.h"
#include "stdio.h"
#include "stdlib.h"
#include "rorthox.h"
#include "tap.h"
#include "string.h"

// A current directory with its NUL at most (syscalls 35 and 36).
#define SHELL_PATH_SIZE 260

// Lines typed at this shell, for Up and Down.
static struct rorthox_history history;

// 1 if <word> is exactly <name>.
static int shell_word_is(const char *word, const char *name)
{
    int length = strlen(name);
    return strlen(word) == length && strncmp(word, name, length) == 0;
}

// The built-in commands: cd [dir] (no dir: 0:/) and pwd. Returns 1 if the line was one.
static int shell_builtin(const char *line)
{
    char words[1024];
    strncpy(words, line, sizeof(words));
    char *name = strtok(words, " ");
    if (!name)
    {
        return 0;
    }
    char *argument = strtok(NULL, " ");
    char *extra = strtok(NULL, " ");
    if (shell_word_is(name, "cd"))
    {
        if (extra)
        {
            print("cd: one directory at most\n");
            return 1;
        }
        const char *dir = argument ? argument : "0:/";
        int res = rorthox_chdir(dir);
        if (res < 0)
        {
            printf("cd: %s: error %i\n", dir, res);
        }
        return 1;
    }
    if (shell_word_is(name, "pwd"))
    {
        char cwd[SHELL_PATH_SIZE];
        int res = rorthox_getcwd(cwd, sizeof(cwd));
        if (res < 0)
        {
            printf("pwd: error %i\n", res);
            return 1;
        }
        printf("%s\n", cwd);
        return 1;
    }
    return 0;
}

int main(int argc, char const *argv[])
{
    print("Codename Spectrum\n");
    print(RORTHOX_NAME " v" RORTHOX_VERSION "\n");
    while (1) {
        print("> ");
        tap_ready("shell");
        char buf[1024];
        rorthox_terminal_readline_history(buf, sizeof(buf), true, &history);

        print("\n");
        rorthox_history_add(&history, buf);

        int words = rorthox_command_word_count(buf);
        if (words > RORTHOX_MAX_COMMAND_ARGUMENTS)
        {
            printf("Too many words (maximum %i).\n", RORTHOX_MAX_COMMAND_ARGUMENTS);
            continue;
        }
        if (words > 0 && !shell_builtin(buf))
        {
            rorthox_system_run(buf);
        }
    }
    return 0;
}
