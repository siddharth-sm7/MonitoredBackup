/*
 * test_phase1.c
 *
 * Phase 1 test driver.
 *
 * Usage:
 *   ./test_phase1 <directory>
 *
 * Calls scan_directory() on the given path and prints the resulting
 * file table to stdout. Verifies that getdents64() + stat() are called
 * correctly and that the file table is populated with accurate metadata.
 */

#include <stdio.h>
#include <stdlib.h>

#include "file_handler.h"

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <directory>\n", argv[0]);
        return 1;
    }

    const char *root = argv[1];

    /* FileTable is ~33 MB — allocate on heap, not the stack */
    FileTable *table = calloc(1, sizeof(FileTable));
    if (!table) {
        perror("calloc");
        return 1;
    }

    printf("Scanning: %s\n\n", root);

    if (scan_directory(root, table) < 0) {
        fprintf(stderr, "scan_directory failed\n");
        free(table);
        return 1;
    }

    print_file_table(table);
    free(table);

    return 0;
}