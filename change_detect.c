/*
 * change_detect.c
 *
 * Phase 2 — Change Detection Layer
 *
 * Responsibilities:
 *   1. Load the previous snapshot from disk with a single open() + read()
 *   2. Compare the live file table against the snapshot entirely in user space
 *   3. Produce a ChangeList: new, modified, and renamed files
 *   4. Write the updated snapshot with write() + rename() (atomic replace)
 *
 * No stdio.  All disk I/O uses raw system calls.
 * hiiii
 */

#include "change_detect.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

/* ------------------------------------------------------------------ */
/* Snapshot format                                                      */
/* ------------------------------------------------------------------ */
/*
 * Each line in the snapshot file:
 *
 *   <inode>\t<size>\t<mtime>\t<mode_octal>\t<path>\n
 *
 * All fields are decimal/octal ASCII — no binary.
 * The path is the last field and may contain spaces (but not tabs).
 *
 * Maximum size of one record:
 *   inode(20) + size(20) + mtime(20) + mode(7) + 4 tabs
 *   + MAX_PATH_LEN(4096) + newline = ~4170 bytes
 */
#define SNAPSHOT_RECORD_MAX  (MAX_PATH_LEN + 128)

/*
 * Upper bound on total snapshot file size.
 * Used to allocate a single read buffer.
 */
#define SNAPSHOT_BUF_MAX     ((size_t)MAX_FILES * SNAPSHOT_RECORD_MAX)

/* ------------------------------------------------------------------ */
/* load_snapshot                                                        */
/* ------------------------------------------------------------------ */

int
load_snapshot(const char *snapshot_path, FileTable *table)
{
    if (!snapshot_path || !table) {
        errno = EINVAL;
        return -1;
    }

    memset(table, 0, sizeof(*table));

    int fd = open(snapshot_path, O_RDONLY);
    if (fd < 0) {
        if (errno == ENOENT) {
            /* No snapshot yet — normal first run, not an error */
            return 0;
        }
        perror("load_snapshot: open");
        return -1;
    }

    /* Allocate a buffer large enough to hold the entire snapshot */
    char *buf = malloc(SNAPSHOT_BUF_MAX + 1);  /* +1 for null terminator */
    if (!buf) {
        perror("load_snapshot: malloc");
        close(fd);
        return -1;
    }

    /*
     * Read the entire snapshot in one call — design goal: single read()
     * per snapshot load, no looping.
     */
    ssize_t n = read(fd, buf, SNAPSHOT_BUF_MAX);
    close(fd);

    if (n < 0) {
        perror("load_snapshot: read");
        free(buf);
        return -1;
    }
    if ((size_t)n == SNAPSHOT_BUF_MAX) {
        fprintf(stderr, "load_snapshot: snapshot too large — "
                        "increase SNAPSHOT_BUF_MAX\n");
        free(buf);
        return -1;
    }

    buf[n] = '\0';  /* null-terminate for safe string parsing */

    /* Parse line by line in user space — no further kernel calls */
    char *line = buf;
    char *end  = buf + n;

    while (line < end) {
        /* Find end of this line */
        char *nl = memchr(line, '\n', (size_t)(end - line));
        if (nl) {
            *nl = '\0';
        } else {
            nl = end - 1;  /* last line, no trailing newline */
        }

        if (*line == '\0') {
            line = nl + 1;
            continue;   /* skip blank lines */
        }

        if (table->count >= MAX_FILES) {
            fprintf(stderr, "load_snapshot: file table full\n");
            free(buf);
            return -1;
        }

        FileEntry *e = &table->entries[table->count];

        /*
         * Parse: inode \t size \t mtime \t mode_octal \t path
         * strsep modifies the string in place — safe since buf is our
         * own heap allocation.
         */
        char *rest = line;
        char *tok;

        tok = strsep(&rest, "\t");
        if (!tok || !rest) goto bad_line;
        e->inode = (ino_t)strtoull(tok, NULL, 10);

        tok = strsep(&rest, "\t");
        if (!tok || !rest) goto bad_line;
        e->size = (off_t)strtoll(tok, NULL, 10);

        tok = strsep(&rest, "\t");
        if (!tok || !rest) goto bad_line;
        e->mtime = (time_t)strtoll(tok, NULL, 10);

        tok = strsep(&rest, "\t");
        if (!tok || !rest) goto bad_line;
        e->mode = (mode_t)strtoul(tok, NULL, 8);

        /* path is the remainder of the line */
        strncpy(e->path, rest, MAX_PATH_LEN - 1);
        e->path[MAX_PATH_LEN - 1] = '\0';

        table->count++;
        line = nl + 1;
        continue;

bad_line:
        fprintf(stderr, "load_snapshot: malformed line, skipping: %s\n", line);
        line = nl + 1;
    }

    free(buf);
    return table->count;
}

/* ------------------------------------------------------------------ */
/* save_snapshot                                                        */
/* ------------------------------------------------------------------ */

int
save_snapshot(const char *snapshot_path, const FileTable *table)
{
    if (!snapshot_path || !table) {
        errno = EINVAL;
        return -1;
    }

    /* Build temp path alongside the real snapshot */
    char tmp_path[MAX_PATH_LEN];
    int r = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", snapshot_path);
    if (r < 0 || (size_t)r >= sizeof(tmp_path)) {
        fprintf(stderr, "save_snapshot: snapshot path too long\n");
        return -1;
    }

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        perror("save_snapshot: open tmp");
        return -1;
    }

    /*
     * Serialise all entries into one heap buffer, then write in a
     * single write() call — design goal: one write() per snapshot save.
     */
    char *buf = malloc(SNAPSHOT_BUF_MAX);
    if (!buf) {
        perror("save_snapshot: malloc");
        close(fd);
        unlink(tmp_path);
        return -1;
    }

    size_t pos = 0;
    for (int i = 0; i < table->count; i++) {
        const FileEntry *e = &table->entries[i];
        int written = snprintf(buf + pos, SNAPSHOT_BUF_MAX - pos,
                               "%llu\t%lld\t%lld\t%07o\t%s\n",
                               (unsigned long long)e->inode,
                               (long long)e->size,
                               (long long)e->mtime,
                               (unsigned int)e->mode,
                               e->path);
        if (written < 0 || (size_t)written >= SNAPSHOT_BUF_MAX - pos) {
            fprintf(stderr, "save_snapshot: buffer overflow at entry %d\n", i);
            free(buf);
            close(fd);
            unlink(tmp_path);
            return -1;
        }
        pos += (size_t)written;
    }

    /* Single write() for the entire snapshot */
    ssize_t nw = write(fd, buf, pos);
    free(buf);
    close(fd);

    if (nw < 0 || (size_t)nw != pos) {
        perror("save_snapshot: write");
        unlink(tmp_path);
        return -1;
    }

    /*
     * Atomically replace the old snapshot.
     * If we crash before rename(), the old snapshot survives intact —
     * worst case we re-copy some files on the next run.
     */
    if (rename(tmp_path, snapshot_path) < 0) {
        perror("save_snapshot: rename");
        unlink(tmp_path);
        return -1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* detect_changes — internal helpers                                    */
/* ------------------------------------------------------------------ */

/*
 * find_by_path()
 *
 * Linear scan of `table` for an entry matching `path`.
 * Returns pointer to entry or NULL.
 */
static const FileEntry *
find_by_path(const FileTable *table, const char *path)
{
    for (int i = 0; i < table->count; i++) {
        if (strcmp(table->entries[i].path, path) == 0)
            return &table->entries[i];
    }
    return NULL;
}

/*
 * find_by_inode()
 *
 * Linear scan of `table` for an entry matching `inode`.
 * Used for rename detection.
 * Returns pointer to entry or NULL.
 */
static const FileEntry *
find_by_inode(const FileTable *table, ino_t inode)
{
    for (int i = 0; i < table->count; i++) {
        if (table->entries[i].inode == inode)
            return &table->entries[i];
    }
    return NULL;
}

/*
 * add_change()
 *
 * Append one entry to the change list.
 * Returns 0 on success, -1 if the list is full.
 */
static int
add_change(ChangeList        *changes,
           const FileEntry   *current,
           const char        *old_path,
           ChangeReason       reason)
{
    if (changes->count >= MAX_CHANGED_FILES) {
        fprintf(stderr, "detect_changes: change list full\n");
        return -1;
    }

    ChangedFile *cf = &changes->entries[changes->count];

    strncpy(cf->path, current->path, MAX_PATH_LEN - 1);
    cf->path[MAX_PATH_LEN - 1] = '\0';

    if (old_path) {
        strncpy(cf->old_path, old_path, MAX_PATH_LEN - 1);
        cf->old_path[MAX_PATH_LEN - 1] = '\0';
    } else {
        cf->old_path[0] = '\0';
    }

    cf->inode  = current->inode;
    cf->size   = current->size;
    cf->mtime  = current->mtime;
    cf->mode   = current->mode;
    cf->reason = reason;

    changes->count++;
    return 0;
}

/* ------------------------------------------------------------------ */
/* detect_changes                                                       */
/* ------------------------------------------------------------------ */

int
detect_changes(const FileTable *current,
               const FileTable *snapshot,
               ChangeList      *changes)
{
    if (!current || !snapshot || !changes) {
        errno = EINVAL;
        return -1;
    }

    memset(changes, 0, sizeof(*changes));

    /*
     * Walk every file in the current scan.
     * For each file, look it up in the snapshot:
     *
     *   - Not found by path, not found by inode  → NEW
     *   - Not found by path, found by inode       → RENAMED
     *   - Found by path, size or mtime differs    → MODIFIED
     *   - Found by path, identical metadata       → unchanged, skip
     */
    for (int i = 0; i < current->count; i++) {
        const FileEntry *cur = &current->entries[i];

        const FileEntry *snap_by_path  = find_by_path(snapshot,  cur->path);
        const FileEntry *snap_by_inode = find_by_inode(snapshot, cur->inode);

        if (!snap_by_path && !snap_by_inode) {
            /* Brand new file */
            if (add_change(changes, cur, NULL, CHANGE_NEW) < 0)
                return -1;

        } else if (!snap_by_path && snap_by_inode) {
            /*
             * Same inode exists in snapshot under a different path —
             * the file has been renamed.
             */
            if (add_change(changes, cur, snap_by_inode->path, CHANGE_RENAMED) < 0)
                return -1;

        } else if (snap_by_path) {
            /*
             * Path exists in snapshot — check if content changed.
             * We compare size and mtime. If either differs, back it up.
             * Inode change with same path means the file was replaced
             * (delete + recreate) — treat as modified.
             */
            if (cur->size  != snap_by_path->size  ||
                cur->mtime != snap_by_path->mtime  ||
                cur->inode != snap_by_path->inode) {
                if (add_change(changes, cur, NULL, CHANGE_MODIFIED) < 0)
                    return -1;
            }
            /* else: identical — no backup needed */
        }
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* print_change_list                                                    */
/* ------------------------------------------------------------------ */

void
print_change_list(const ChangeList *changes)
{
    static const char *reason_str[] = {
        [CHANGE_NEW]      = "NEW     ",
        [CHANGE_MODIFIED] = "MODIFIED",
        [CHANGE_RENAMED]  = "RENAMED ",
    };

    printf("%-10s  %-60s  %s\n", "REASON", "PATH", "OLD PATH");
    printf("%-10s  %-60s  %s\n", "------", "----", "--------");

    for (int i = 0; i < changes->count; i++) {
        const ChangedFile *cf = &changes->entries[i];
        printf("%-10s  %-60s  %s\n",
               reason_str[cf->reason],
               cf->path,
               cf->reason == CHANGE_RENAMED ? cf->old_path : "-");
    }

    printf("\nTotal changed: %d\n", changes->count);
}
