/*
 * file_handler.c
 *
 * Phase 1 — File Handling Layer
 *
 * Scans a directory tree using raw system calls:
 *   - getdents64()  to read all directory entries in one kernel call per dir
 *   - stat()        to collect metadata for each file
 *   - open()/close() for directory file descriptors
 *
 * No stdio, no libc directory helpers (opendir/readdir).
 * All I/O goes directly through syscalls.
 */

/* _GNU_SOURCE is passed via Makefile — required for SYS_getdents64 */
#include "file_handler.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>

/* Raw syscall headers */
#include <unistd.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <dirent.h>         /* struct dirent64, DT_* constants */

/*
 * The kernel's getdents64 returns struct dirent64 records (exposed by
 * glibc's <dirent.h> as struct dirent64 with _GNU_SOURCE).  We call
 * the syscall directly so no glibc directory-layer is involved.
 */
typedef struct dirent64 LinuxDirent64;

/* ------------------------------------------------------------------ */
/* getdents64 shim                                                      */
/* ------------------------------------------------------------------ */
/*
 * glibc has not always exposed getdents64() as a standard function.
 * Calling it through syscall() is the portable raw approach and makes
 * the direct syscall nature of this layer explicit.
 */
static inline long
getdents64_raw(int fd, void *buf, unsigned int count)
{
    return syscall(SYS_getdents64, fd, buf, count);
}

/* ------------------------------------------------------------------ */
/* Internal recursive scanner                                           */
/* ------------------------------------------------------------------ */

/*
 * _scan_recursive()
 *
 * Internal helper. Scans the directory already open as `dir_fd`.
 * `dir_path` is the human-readable path used to build full file paths.
 * `root_len` is the length of the original root path — used to form
 * relative paths stored in the file table.
 *
 * Returns 0 on success, -1 on error.
 */
static int
_scan_recursive(int dir_fd,
                const char *dir_path,
                size_t      root_len,
                FileTable  *table)
{
    /*
     * Stack-allocate the getdents64 buffer.
     * 32 KB means most small directories return all entries in one call.
     */
    char buf[DENTS_BUF_SIZE];

    for (;;) {
        long n = getdents64_raw(dir_fd, buf, sizeof(buf));
        if (n < 0) {
            perror("getdents64");
            return -1;
        }
        if (n == 0) {
            /* no more entries in this directory */
            break;
        }

        /* Walk through the returned entries */
        long offset = 0;
        while (offset < n) {
            LinuxDirent64 *dent =
                (LinuxDirent64 *)(buf + offset);

            offset += dent->d_reclen;

            /* Skip . and .. */
            if (dent->d_name[0] == '.' &&
                (dent->d_name[1] == '\0' ||
                 (dent->d_name[1] == '.' && dent->d_name[2] == '\0'))) {
                continue;
            }

            /* Build the full path for this entry */
            char full_path[MAX_PATH_LEN];
            int len = snprintf(full_path, sizeof(full_path),
                               "%s/%s", dir_path, dent->d_name);
            if (len < 0 || (size_t)len >= sizeof(full_path)) {
                fprintf(stderr, "path too long, skipping: %s/%s\n",
                        dir_path, dent->d_name);
                continue;
            }

            if (dent->d_type == DT_DIR) {
                /*
                 * Recurse into subdirectory.
                 * Open using O_RDONLY | O_DIRECTORY — this is the correct
                 * way to open a directory for getdents64().
                 */
                int sub_fd = open(full_path, O_RDONLY | O_DIRECTORY);
                if (sub_fd < 0) {
                    fprintf(stderr, "open dir failed: %s: %s\n",
                            full_path, strerror(errno));
                    /* Non-fatal: skip unreadable directories */
                    continue;
                }

                if (_scan_recursive(sub_fd, full_path, root_len, table) < 0) {
                    close(sub_fd);
                    return -1;
                }
                close(sub_fd);

            } else if (dent->d_type == DT_REG) {
                /*
                 * Regular file — collect metadata via stat().
                 * stat() fills in st_size, st_ino, st_mtime, st_mode.
                 */
                if (table->count >= MAX_FILES) {
                    fprintf(stderr, "file table full — increase MAX_FILES\n");
                    return -1;
                }

                struct stat st;
                if (stat(full_path, &st) < 0) {
                    fprintf(stderr, "stat failed: %s: %s\n",
                            full_path, strerror(errno));
                    /* Non-fatal: skip files we cannot stat */
                    continue;
                }

                FileEntry *entry = &table->entries[table->count];

                /*
                 * Store the path relative to the scan root.
                 * This keeps snapshot entries portable if the backup is
                 * moved to a different mount point later.
                 */
                const char *rel = full_path + root_len;
                if (*rel == '/') rel++;   /* strip leading slash */

                strncpy(entry->path, rel, MAX_PATH_LEN - 1);
                entry->path[MAX_PATH_LEN - 1] = '\0';

                entry->inode = st.st_ino;
                entry->size  = st.st_size;
                entry->mtime = st.st_mtime;
                entry->mode  = st.st_mode & 0777;  /* permission bits only */

                table->count++;

            } else if (dent->d_type == DT_LNK) {
                /*
                 * Symbolic links: skip for now.
                 * A future phase can handle them with lstat() + readlink().
                 */
            }
            /* Other types (devices, sockets, etc.) are silently skipped. */
        }
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

int
scan_directory(const char *root_path, FileTable *table)
{
    if (!root_path || !table) {
        errno = EINVAL;
        return -1;
    }

    /* Reset the table */
    memset(table, 0, sizeof(*table));

    /* Open the root directory */
    int root_fd = open(root_path, O_RDONLY | O_DIRECTORY);
    if (root_fd < 0) {
        fprintf(stderr, "scan_directory: cannot open root '%s': %s\n",
                root_path, strerror(errno));
        return -1;
    }

    int ret = _scan_recursive(root_fd, root_path, strlen(root_path), table);
    close(root_fd);
    return ret;
}

void
print_file_table(const FileTable *table)
{
    printf("%-60s  %8s  %10s  %6s  %s\n",
           "PATH", "SIZE", "INODE", "MODE", "MTIME");
    printf("%-60s  %8s  %10s  %6s  %s\n",
           "----", "----", "-----", "----", "-----");

    for (int i = 0; i < table->count; i++) {
        const FileEntry *e = &table->entries[i];

        /* Format mtime as a short timestamp */
        char tbuf[32];
        struct tm *tm_info = localtime(&e->mtime);
        strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", tm_info);

        printf("%-60s  %8lld  %10lu  %06o  %s\n",
               e->path,
               (long long)e->size,
               (unsigned long)e->inode,
               (unsigned int)e->mode,
               tbuf);
    }

    printf("\nTotal files: %d\n", table->count);
}