/*
 * Replays files through a fuzz target's LLVMFuzzerTestOneInput() without libFuzzer, built with the
 * host compiler and the address and undefined-behaviour sanitizers: the committed cases of
 * scripts/fuzz/cases/ and the seeds (scripts/fuzz.sh replay, scripts/tests/fuzz-cases.sh).
 * All files go through one process, so an input that depends on state an earlier one left behind fails too.
 *
 *   replay [-v] <file>...     -v names each file on stderr before it runs
 *
 * Last line: "replay: <n> inputs"; a failing input ends the process (abort or a sanitizer report).
 */
#include "host.h"

void *malloc(unsigned long size);
void free(void *ptr);
long lseek(int fd, long offset, int whence);
long write(int fd, const void *buf, unsigned long count);

// The path of the file being fed in, for a harness that expects a result from the name of a case.
const char *fuzz_case_name;

int LLVMFuzzerTestOneInput(const unsigned char *data, unsigned long size);

static unsigned long name_length(const char *name)
{
    unsigned long n = 0;
    while (name[n])
    {
        n++;
    }
    return n;
}

int main(int argc, char **argv)
{
    int verbose = argc > 1 && argv[1][0] == '-' && argv[1][1] == 'v' && !argv[1][2];
    int inputs = 0;
    for (int i = 1 + verbose; i < argc; i++)
    {
        int fd = open(argv[i], O_RDONLY);
        long size = fd < 0 ? -1 : lseek(fd, 0, 2);
        if (size < 0)
        {
            printf("replay: cannot read %s\n", argv[i]);
            return 2;
        }
        unsigned char *data = malloc(size ? size : 1);
        if (!data || pread(fd, data, size, 0) != size)
        {
            printf("replay: cannot read %s\n", argv[i]);
            return 2;
        }
        close(fd);
        if (verbose)
        {
            write(2, "at ", 3);
            write(2, argv[i], name_length(argv[i]));
            write(2, "\n", 1);
        }
        fuzz_case_name = argv[i];
        LLVMFuzzerTestOneInput(data, size);
        free(data);
        inputs++;
    }
    printf("replay: %d inputs\n", inputs);
    return 0;
}
