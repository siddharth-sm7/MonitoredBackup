#ifndef CHANGE_DETECT_H
#define CHANGE_DETECT_H

#include "file_handler.h"

/*
 * Maximum number of changed files the change list can hold.
 * Sized to match MAX_FILES — worst case every file is new.
 */
#define MAX_CHANGED_FILES   MAX_FILES

/*
 * Why each file needs to be backed up.
 */
typedef enum {
    CHANGE_NEW      = 0,   /* file did not exist in the previous snapshot */
    CHANGE_MODIFIED = 1,   /* size or mtime differs from snapshot          */
    CHANGE_RENAMED  = 2,   /* same inode, different path                   */
} ChangeReason;

/*
 * One entry in the changed-file list produced by detect_changes().
 */
typedef struct {
    char         path[MAX_PATH_LEN];      /* relative path of the file       */
    char         old_path[MAX_PATH_LEN];  /* previous path (RENAMED only)    */
    ino_t        inode;
    off_t        size;
    time_t       mtime;
    mode_t       mode;
    ChangeReason reason;
} ChangedFile;

/*
 * The result of one change-detection pass.
 */
typedef struct {
    ChangedFile entries[MAX_CHANGED_FILES];
    int         count;
} ChangeList;

/* ------------------------------------------------------------------ */
/* Snapshot I/O                                                         */
/* ------------------------------------------------------------------ */

/*
 * load_snapshot()
 *
 * Load the previous scan snapshot from snapshot_path into table.
 * Snapshot format — one line per file:
 *
 *   <inode>\t<size>\t<mtime>\t<mode_octal>\t<path>\n
 *
 * The entire file is read in a single read() call.
 *
 * Returns the number of entries loaded (>= 0), or -1 on error.
 * Returns 0 if the snapshot does not yet exist (normal first run).
 */
int load_snapshot(const char *snapshot_path, FileTable *table);

/*
 * save_snapshot()
 *
 * Serialise table to snapshot_path using a single write() call,
 * then atomically replace the previous snapshot via rename().
 *
 * Called after all files are successfully copied so the snapshot always
 * reflects only successfully backed-up state.
 *
 * Returns 0 on success, -1 on error.
 */
int save_snapshot(const char *snapshot_path, const FileTable *table);

/* ------------------------------------------------------------------ */
/* Change detection                                                     */
/* ------------------------------------------------------------------ */

/*
 * detect_changes()
 *
 * Compare current (live scan) against snapshot (previous scan).
 * Populate changes with files that are new, modified, or renamed.
 *
 * Rename detection: if a file's inode matches a snapshot entry but the
 * path differs, it is classified as CHANGE_RENAMED and the old path is
 * stored in changed_file.old_path.
 *
 * All comparison work is done in user space — no additional kernel
 * calls are made by this function.
 *
 * Returns 0 on success, -1 if the change list overflows.
 */
int detect_changes(const FileTable *current,
                   const FileTable *snapshot,
                   ChangeList      *changes);

/*
 * print_change_list()
 *
 * Dump the change list to stdout — used for Phase 2 testing.
 */
void print_change_list(const ChangeList *changes);

#endif /* CHANGE_DETECT_H */
