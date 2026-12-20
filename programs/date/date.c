#include "rorthox.h"

// Writes <value> as <digits> decimal digits with leading zeros to out.
static void date_digits(char *out, int value, int digits)
{
    for (int i = digits - 1; i >= 0; i--)
    {
        out[i] = '0' + value % 10;
        value /= 10;
    }
}

// date: prints the CMOS clock as YYYY-MM-DD HH:MM:SS (syscall 32). Returns 0, or the error of
// get_time when the clock can't be read.
int main(int argc, char **argv)
{
    struct rorthox_time now;
    int res = rorthox_get_time(&now);
    if (res < 0)
    {
        return res;
    }
    char line[] = "YYYY-MM-DD HH:MM:SS\n";
    date_digits(line, now.year, 4);
    date_digits(line + 5, now.month, 2);
    date_digits(line + 8, now.day, 2);
    date_digits(line + 11, now.hour, 2);
    date_digits(line + 14, now.minute, 2);
    date_digits(line + 17, now.second, 2);
    print(line);
    return 0;
}
