#ifndef FILE_HANDLER_H
#define FILE_HANDLER_H

#include <stdint.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>

/* Maximum path length */
#define MAX_PATH_LEN    4096

/* Maximum number of files in the file table */
#define MAX_FILES       8192

/* Buffer size for getdents64() — large to minimize kernel round trips */
#define DENTS_BUF_SIZE  (32 * 1024)   /* 32 KB */

/*
 * One entry in the in-memory file table.
 * Populated by the file handling layer via stat().
 */
typedef struct {
    char     path[MAX_PATH_LEN];   /* full path relative to scan root    */
    ino_t    inode;                /* inode number                       */
    off_t    size;                 /* file size in bytes                 */
    time_t   mtime;                /* last modification time (seconds)   */
    mode_t   mode;                 /* permission bits (from st_mode)     */
} FileEntry;

/*
 * The file table — a flat array of FileEntry structs and a count.
 * Built fresh by scan_directory() on each scan cycle.
 */
typedef struct {
    FileEntry entries[MAX_FILES];
    int       count;
} FileTable;

/*
 * scan_directory()
 *
 * Recursively scan the directory at `root_path`, populating `table`
 * with one FileEntry per regular file discovered.
 *
 * Uses getdents64() with a DENTS_BUF_SIZE buffer — one call per
 * directory — followed by stat() on each file.
 *
 * Returns 0 on success, -1 on error (errno set by failing syscall).
 */
int scan_directory(const char *root_path, FileTable *table);

/*
 * print_file_table()
 *
 * Dump the file table to stdout — used for Phase 1 testing.
 */
void print_file_table(const FileTable *table);

#endif /* FILE_HANDLER_H */