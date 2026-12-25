/* SPDX-License-Identifier: Apache-2.0
 * The program that setup.sh installs: it notes that it ran, and stays when it
 * gets an argument. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    FILE *f = fopen("C:\\ran.txt", "a");
    const char *name = strrchr(argv[0], '\\');
    if (f) {
        fprintf(f, "%s %s\n", name ? name + 1 : argv[0], VERSION);
        fclose(f);
    }
    if (argc > 1) Sleep(120000);
    return 0;
}
