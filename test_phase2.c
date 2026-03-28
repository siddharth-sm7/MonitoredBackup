/*
 * test_phase2.c
 *
 * Phase 2 test driver — Change Detection Layer.
 *
 * Usage:
 *   ./test_phase2 <source_dir> <snapshot_file>
 *
 * Run 1: no snapshot exists yet — every file is reported as NEW.
 *         Snapshot is written to <snapshot_file>.
 *
 * Run 2: snapshot exists — only modified/new/renamed files are reported.
 *         Try modifying a file between runs to see MODIFIED.
 *         Try renaming a file between runs to see RENAMED.
 *
 * This test exercises:
 *   scan_directory()   — Phase 1
 *   load_snapshot()    — Phase 2
 *   detect_changes()   — Phase 2
 *   save_snapshot()    — Phase 2 (written at end, simulating post-backup)
 */

#include <stdio.h>
#include <stdlib.h>

#include "file_handler.h"
#include "change_detect.h"

int main(int argc, char *argv[])
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <source_dir> <snapshot_file>\n", argv[0]);
        return 1;
    }

    const char *source_dir    = argv[1];
    const char *snapshot_path = argv[2];

    /* All three tables are large — heap allocate */
    FileTable  *current  = calloc(1, sizeof(FileTable));
    FileTable  *snapshot = calloc(1, sizeof(FileTable));
    ChangeList *changes  = calloc(1, sizeof(ChangeList));

    if (!current || !snapshot || !changes) {
        perror("calloc");
        return 1;
    }

    /* ---- Phase 1: scan the source directory ---- */
    printf("=== Phase 1: Scanning '%s' ===\n\n", source_dir);
    if (scan_directory(source_dir, current) < 0) {
        fprintf(stderr, "scan_directory failed\n");
        return 1;
    }
    printf("Files found: %d\n\n", current->count);

    /* ---- Phase 2a: load previous snapshot ---- */
    printf("=== Phase 2a: Loading snapshot '%s' ===\n\n", snapshot_path);
    int snap_count = load_snapshot(snapshot_path, snapshot);
    if (snap_count < 0) {
        fprintf(stderr, "load_snapshot failed\n");
        return 1;
    }
    if (snap_count == 0) {
        printf("No snapshot found — first run, all files will be NEW.\n\n");
    } else {
        printf("Snapshot loaded: %d entries\n\n", snap_count);
    }

    /* ---- Phase 2b: detect changes (pure user-space) ---- */
    printf("=== Phase 2b: Detecting changes ===\n\n");
    if (detect_changes(current, snapshot, changes) < 0) {
        fprintf(stderr, "detect_changes failed\n");
        return 1;
    }
    print_change_list(changes);

    /* ---- Phase 2c: save updated snapshot ---- */
    /*
     * In the real system this is called by the backup layer only after
     * all files are successfully copied. Here we call it immediately
     * to simulate a completed backup cycle.
     */
    printf("\n=== Phase 2c: Saving snapshot ===\n\n");
    if (save_snapshot(snapshot_path, current) < 0) {
        fprintf(stderr, "save_snapshot failed\n");
        return 1;
    }
    printf("Snapshot saved to '%s' (%d entries).\n", snapshot_path, current->count);
    printf("Run again to see zero changes (unless files are modified).\n");

    free(current);
    free(snapshot);
    free(changes);

    return 0;
}
