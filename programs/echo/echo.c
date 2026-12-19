#include "rorthox.h"

// echo [word...]: prints the words with single spaces between them and a newline.
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
    {
        if (i > 1)
        {
            print(" ");
        }
        print(argv[i]);
    }
    print("\n");
    return 0;
}
