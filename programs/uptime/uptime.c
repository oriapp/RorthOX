#include "rorthox.h"
#include "stdlib.h"

// Writes <value> (0-99) as two decimal digits to out.
static void uptime_digits(char *out, uint32_t value)
{
    out[0] = '0' + value / 10;
    out[1] = '0' + value % 10;
}

// uptime: prints the time since boot as "up <d>d <hh>:<mm>:<ss>", counted in timer ticks
// (syscall 19), which wrap modulo 2^32.
int main(int argc, char **argv)
{
    uint32_t seconds = rorthox_get_ticks() / RORTHOX_TICKS_PER_SECOND;
    char clock[] = "d hh:mm:ss\n";
    uptime_digits(clock + 2, seconds / 3600 % 24);
    uptime_digits(clock + 5, seconds / 60 % 60);
    uptime_digits(clock + 8, seconds % 60);
    print("up ");
    print(itoa(seconds / 86400));
    print(clock);
    return 0;
}
