#include "shell.h"
#include "complete.h"
#include "rorthox-config.h"
#include "stdio.h"
#include "stdlib.h"
#include "rorthox.h"
#include "tap.h"
#include "string.h"
#include "../../../include/rorthox/environment.h"

// A current directory with its NUL at most (syscalls 35 and 36).
#define SHELL_PATH_SIZE 260
// Background programs the shell still has to reap: as many as there are process slots.
#define SHELL_JOBS 16
// How much of a background program's name the shell keeps for its status line.
#define SHELL_JOB_NAME_SIZE 32

// The prompt is the current directory and "> "; a directory longer than this is shortened from the left.
#define SHELL_PROMPT_DIR_MAX 38
// The directory, "> " and the NUL.
#define SHELL_PROMPT_SIZE (SHELL_PROMPT_DIR_MAX + 3)

// Lines typed at this shell, for Up and Down; Tab completes words (complete.c).
static struct rorthox_history history;
static char prompt[SHELL_PROMPT_SIZE] = "> ";
static const struct rorthox_readline readline_options = {&history, shell_complete, prompt};

// Programs started with a trailing '&' that haven't been reaped yet (pid 0: a free entry).
struct shell_job
{
    int pid;
    char name[SHELL_JOB_NAME_SIZE];
};
static struct shell_job jobs[SHELL_JOBS];

// 1 if <word> is exactly <name>.
static int shell_word_is(const char *word, const char *name)
{
    int length = strlen(name);
    return strlen(word) == length && strncmp(word, name, length) == 0;
}

// 1 if <name> is an environment name: [A-Za-z_][A-Za-z0-9_]*, 1-31 characters.
static int shell_name_ok(const char *name)
{
    int i = 0;
    for (; name[i]; i++)
    {
        char c = name[i];
        bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (i >= RORTHOX_ENVIRONMENT_NAME_MAX || (!letter && (i == 0 || !isdigit(c))))
        {
            return 0;
        }
    }
    return i > 0;
}

// Splits <line> at spaces in place into words (at most RORTHOX_MAX_COMMAND_ARGUMENTS, the caller
// checked), with a NULL after the last. Returns how many.
static int shell_split(char *line, char **words)
{
    int count = 0;
    char *word = strtok(line, " ");
    while (word && count < RORTHOX_MAX_COMMAND_ARGUMENTS)
    {
        words[count++] = word;
        word = strtok(NULL, " ");
    }
    words[count] = NULL;
    return count;
}

// A word that is exactly $NAME becomes NAME's value, or goes when NAME is unset or empty.
// Returns how many words are left, with a NULL after the last.
static int shell_expand(char **words, int count)
{
    int kept = 0;
    for (int i = 0; i < count; i++)
    {
        char *word = words[i];
        if (word[0] == '$' && shell_name_ok(word + 1))
        {
            word = getenv(word + 1);
            if (!word || !word[0])
            {
                continue;
            }
        }
        words[kept++] = word;
    }
    words[kept] = NULL;
    return kept;
}

// set: lists the environment, one NAME=VALUE a line.
static void shell_set_list(void)
{
    unsigned int length;
    const char *block = rorthox_environment(&length);
    for (unsigned int at = 0; at < length; at += strlen(block + at) + 1)
    {
        printf("%s\n", block + at);
    }
}

// set NAME=value: an empty value removes NAME.
static void shell_set(const char *assignment)
{
    char name[RORTHOX_ENVIRONMENT_NAME_MAX + 2];
    int length = 0;
    while (assignment[length] && assignment[length] != '=')
    {
        length++;
    }
    if (!assignment[length])
    {
        print("set: NAME=value\n");
        return;
    }
    // A longer name is refused by setenv and unsetenv anyway.
    strncpy(name, assignment, length + 1 < (int)sizeof(name) ? length + 1 : (int)sizeof(name));
    const char *value = assignment + length + 1;
    int res = value[0] ? setenv(name, value) : unsetenv(name);
    if (res < 0)
    {
        printf("set: %s: error %i\n", assignment, res);
    }
}

// kill pid...: asks each process to end (syscall 42), in order. Like a program it reports a status
// line, the error of the first pid that failed (-EINVARG for a word that is no number).
static void shell_kill(char **words, int count)
{
    if (count < 2)
    {
        print("kill: pid...\n");
        return;
    }
    int status = 0;
    for (int i = 1; i < count; i++)
    {
        // An optional '-' and digits that fit an int
        const char *word = words[i];
        bool negative = word[0] == '-';
        int at = negative ? 1 : 0;
        int value = 0;
        int res = word[at] ? 0 : -EINVARG;
        for (int j = at; res == 0 && word[j]; j++)
        {
            int digit = word[j] - '0';
            if (!isdigit(word[j]) || value > (2147483647 - digit) / 10)
            {
                res = -EINVARG;
                break;
            }
            value = value * 10 + digit;
        }
        if (res == 0)
        {
            res = rorthox_kill(negative ? -value : value);
        }
        if (res < 0 && status == 0)
        {
            status = res;
        }
    }
    if (status != 0)
    {
        printf("kill: status %i\n", status);
    }
}

// The built-in commands: cd [dir] (no dir: 0:/), pwd, set, set NAME=value and kill pid...
// Returns 1 if the command was one.
static int shell_builtin(char **words, int count)
{
    if (shell_word_is(words[0], "kill"))
    {
        shell_kill(words, count);
        return 1;
    }
    if (shell_word_is(words[0], "cd"))
    {
        if (count > 2)
        {
            print("cd: one directory at most\n");
            return 1;
        }
        const char *dir = count > 1 ? words[1] : "0:/";
        int res = rorthox_chdir(dir);
        if (res < 0)
        {
            printf("cd: %s: error %i\n", dir, res);
        }
        return 1;
    }
    if (shell_word_is(words[0], "pwd"))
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
    if (shell_word_is(words[0], "set"))
    {
        if (count > 2)
        {
            print("set: one NAME=value at most\n");
        }
        else if (count == 2)
        {
            shell_set(words[1]);
        }
        else
        {
            shell_set_list();
        }
        return 1;
    }
    return 0;
}

// Keeps a background program for shell_reap. With every entry taken it isn't kept: the kernel
// drops its status once the parent has too many.
static void shell_job_add(int pid, const char *name)
{
    for (int i = 0; i < SHELL_JOBS; i++)
    {
        if (!jobs[i].pid)
        {
            jobs[i].pid = pid;
            strncpy(jobs[i].name, name, sizeof(jobs[i].name));
            return;
        }
    }
}

// Reaps the background programs that have ended, with a line for a nonzero status.
static void shell_reap(void)
{
    for (int i = 0; i < SHELL_JOBS; i++)
    {
        if (!jobs[i].pid)
        {
            continue;
        }
        int status = 0;
        int res = rorthox_wait(jobs[i].pid, &status, RORTHOX_WAIT_NOHANG);
        if (res == 0)
        {
            continue;
        }
        // -ECHILD: the kernel dropped its status.
        if (res > 0 && status != 0)
        {
            printf("%s: status %i\n", jobs[i].name, status);
        }
        jobs[i].pid = 0;
    }
}

// Starts a program and, unless it runs in the background, waits until it ends.
static void shell_run(char **words, bool background)
{
    int pid;
    int res = rorthox_spawn_line((const char *const *)words, background, &pid);
    if (res == -ENOENT)
    {
        printf("%s: not found\n", words[0]);
        return;
    }
    if (res < 0)
    {
        printf("%s: error %i\n", words[0], res);
        return;
    }
    if (background)
    {
        shell_job_add(pid, words[0]);
        printf("[%i]\n", pid);
        return;
    }

    int status = 0;
    res = rorthox_wait(pid, &status, 0);
    if (res < 0)
    {
        printf("%s: error %i\n", words[0], res);
    }
    else if (status != 0)
    {
        printf("%s: status %i\n", words[0], status);
    }
}

// Writes "<current directory>> " to the prompt. A long directory keeps "..." and its last characters,
// starting at a '/' when there is one; without a directory the prompt is just "> ".
static void shell_make_prompt(void)
{
    char cwd[SHELL_PATH_SIZE];
    if (rorthox_getcwd(cwd, sizeof(cwd)) < 0)
    {
        strcpy(prompt, "> ");
        return;
    }
    const char *dir = cwd;
    int length = strlen(cwd);
    int out = 0;
    if (length > SHELL_PROMPT_DIR_MAX)
    {
        dir = cwd + length - (SHELL_PROMPT_DIR_MAX - 3);
        for (const char *p = dir; *p; p++)
        {
            if (*p == '/')
            {
                dir = p;
                break;
            }
        }
        prompt[out++] = '.';
        prompt[out++] = '.';
        prompt[out++] = '.';
    }
    while (*dir)
    {
        prompt[out++] = *dir++;
    }
    prompt[out++] = '>';
    prompt[out++] = ' ';
    prompt[out] = 0;
}

int main(int argc, char const *argv[])
{
    // The kernel starts a shell on each console with CONSOLE=1 to 4. The marker before each prompt
    // names the shell: "shell" on console 1, "shell2" to "shell4" on the others.
    char ready[16] = "shell";
    const char *console = getenv("CONSOLE");
    if (console && strlen(console) == 1 && console[0] >= '2' && console[0] <= '9')
    {
        ready[5] = console[0];
        ready[6] = 0;
    }

    print(RORTHOX_NAME " v" RORTHOX_VERSION "\n");
    while (1) {
        shell_reap();
        shell_make_prompt();
        print(prompt);
        tap_ready(ready);
        char buf[1024];
        rorthox_terminal_readline_history(buf, sizeof(buf), true, &readline_options);

        print("\n");
        rorthox_history_add(&history, buf);

        if (rorthox_command_word_count(buf) > RORTHOX_MAX_COMMAND_ARGUMENTS)
        {
            printf("Too many words (maximum %i).\n", RORTHOX_MAX_COMMAND_ARGUMENTS);
            continue;
        }
        char *words[RORTHOX_MAX_COMMAND_ARGUMENTS + 1];
        int count = shell_split(buf, words);
        // A separate '&' at the end, as typed (not from a $NAME), runs the program in the background.
        bool background = count > 0 && shell_word_is(words[count - 1], "&");
        if (background)
        {
            words[--count] = NULL;
        }
        count = shell_expand(words, count);
        if (count > 0 && !shell_builtin(words, count))
        {
            shell_run(words, background);
        }
    }
    return 0;
}
