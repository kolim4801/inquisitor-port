/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "core/core.h"

int main(int argc, char *argv[])
{
    if (argc == 1) {
        (void)inq_core_name();
        (void)inq_core_api_version();
        puts("inquisitorport 0.1.0");
        return 0;
    }

    if (argc == 2) {
        if (strcmp(argv[1], "--version") == 0) {
            puts("inquisitorport 0.1.0");
            return 0;
        }
        if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
            puts("Usage: inquisitorport [--version|--help]");
            return 0;
        }
    }

    fputs("inquisitorport: unknown argument\n", stderr);
    return 2;
}
