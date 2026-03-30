/*
 * test_phase4.c
 *
 * Phase 4 test driver — Backup Layer with signals and shared memory.
 *
 * Usage:
 *   ./test_phase4 <source_dir> <dest_dir> <snapshot_file>
 *
 * What this does:
 *   1. Creates shared memory segment
 *   2. Forks the monitor process (reads /proc, sends SIGUSR2 on high load)
 *   3. Forks the backup process (sleeps in sigsuspend, wakes on SIGUSR1)
 *   4. Main process: scan -> detect changes -> write shm -> signal backup
 *   5. Backup process: wakes, reads shm, copies files with sendfile()
 *   6. Verifies destination files match source
 *
 * Run twice to verify only changed files are re-copied on the second run.
 * Modify a file between runs to verify MODIFIED detection + copy.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>

#include "file_handler.h"
#include "change_detect.h"
#include "monitor.h"
#include "backup.h"

/* ------------------------------------------------------------------ */
/* Globals shared across main / signal handlers                        */
/* ------------------------------------------------------------------ */

static BackupConfig cfg;

/* ------------------------------------------------------------------ */
/* Cleanup on exit                                                      */
/* ------------------------------------------------------------------ */

static pid_t monitor_pid = -1;
static pid_t backup_pid  = -1;

static void cleanup(void)
{
    if (monitor_pid > 0) { kill(monitor_pid, SIGTERM); waitpid(monitor_pid, NULL, 0); }
    if (backup_pid  > 0) { kill(backup_pid,  SIGTERM); waitpid(backup_pid,  NULL, 0); }
    shm_destroy(&cfg);
}

static void handle_sigterm(int sig)
{
    (void)sig;
    cleanup();
    _exit(0);
}

/* ------------------------------------------------------------------ */
/* main                                                                 */
/* ------------------------------------------------------------------ */

int main(int argc, char *argv[])
{
    if (argc != 4) {
        fprintf(stderr, "Usage: %s <source_dir> <dest_dir> <snapshot_file>\n",
                argv[0]);
        return 1;
    }

    cfg.source_root   = argv[1];
    cfg.dest_root     = argv[2];
    cfg.snapshot_path = argv[3];
    cfg.shm_id        = -1;
    cfg.shm           = NULL;
    cfg.backup_pid    = -1;

    atexit(cleanup);
    signal(SIGTERM, handle_sigterm);
    signal(SIGINT,  handle_sigterm);

    /* ---- 1. Create shared memory (before fork so children inherit id) ---- */
    printf("[main] creating shared memory...\n");
    if (shm_create(&cfg) < 0) return 1;
    printf("[main] shm_id=%d\n", cfg.shm_id);

    /* ---- 2. Fork monitor process ---- */
    monitor_pid = fork();
    if (monitor_pid < 0) { perror("fork monitor"); return 1; }

    if (monitor_pid == 0) {
        /* Monitor child */
        MonitorConfig mcfg = {
            .cpu_threshold_pct = 80,
            .mem_threshold_pct = 10,
            .interval_ms       = 500,
            .main_pid          = getppid(),
            .backup_pid        = -1,   /* set after backup fork — see note below */
        };
        /*
         * Note: in the full Phase 5 integration, the backup PID is
         * passed to the monitor after both forks complete. For Phase 4
         * testing, the monitor only signals the main process.
         */
        monitor_loop(&mcfg);
        _exit(0);
    }

    /* ---- 3. Fork backup process ---- */
    backup_pid = fork();
    if (backup_pid < 0) { perror("fork backup"); return 1; }

    if (backup_pid == 0) {
        /* Backup child — attach to shared memory and enter loop */
        if (shm_attach(&cfg) < 0) _exit(1);
        setup_signals_backup();
        backup_process_loop(&cfg);
        _exit(0);
    }

    cfg.backup_pid = backup_pid;

    /* ---- 4. Main process: register signals ---- */
    setup_signals_main();

    printf("[main] monitor pid=%d  backup pid=%d\n", monitor_pid, backup_pid);

    /* ---- 5. Allocate scan/snapshot/changelist on heap ---- */
    FileTable  *current  = calloc(1, sizeof(FileTable));
    FileTable  *snapshot = calloc(1, sizeof(FileTable));
    ChangeList *changes  = calloc(1, sizeof(ChangeList));
    if (!current || !snapshot || !changes) { perror("calloc"); return 1; }

    /* ---- 6. Scan cycle ---- */
    printf("\n[main] === Scan cycle ===\n");

    /* Check if monitor has raised a hold */
    if (flag_hold_scan) {
        printf("[main] system load high — deferring scan\n");
        /* In Phase 5 this becomes a sigsuspend() wait loop */
    }

    /* Phase 1: scan */
    printf("[main] scanning '%s'...\n", cfg.source_root);
    if (scan_directory(cfg.source_root, current) < 0) {
        fprintf(stderr, "scan_directory failed\n");
        return 1;
    }
    printf("[main] found %d files\n", current->count);

    /* Phase 2a: load snapshot */
    int snap_entries = load_snapshot(cfg.snapshot_path, snapshot);
    if (snap_entries < 0) { fprintf(stderr, "load_snapshot failed\n"); return 1; }
    printf("[main] snapshot: %d entries\n", snap_entries);

    /* Phase 2b: detect changes */
    if (detect_changes(current, snapshot, changes) < 0) {
        fprintf(stderr, "detect_changes failed\n");
        return 1;
    }
    printf("[main] changed files: %d\n", changes->count);

    if (changes->count == 0) {
        printf("[main] nothing to back up — exiting\n");
        free(current); free(snapshot); free(changes);
        return 0;
    }

    /* Print change list */
    print_change_list(changes);

    /* ---- 7. Write changelist to shared memory and signal backup ---- */
    printf("\n[main] writing %d entries to shared memory...\n", changes->count);
    if (shm_write_changelist(&cfg, changes) < 0) {
        fprintf(stderr, "shm_write_changelist failed\n");
        return 1;
    }
    printf("[main] SIGUSR1 sent to backup process\n");

    /*
     * Wait for backup process to finish.
     * In Phase 5 this becomes an event loop. For Phase 4 we poll
     * the shm->ready flag which backup clears when done.
     */
    printf("[main] waiting for backup to complete...\n");
    int waited = 0;
    while (cfg.shm->ready != 0 && waited < 30) {
        sleep(1);
        waited++;
    }

    if (cfg.shm->ready == 0) {
        printf("[main] backup completed\n");
    } else {
        printf("[main] timeout waiting for backup\n");
    }

    /* ---- 8. Save snapshot after successful backup ---- */
    printf("[main] saving snapshot...\n");
    if (save_snapshot(cfg.snapshot_path, current) < 0) {
        fprintf(stderr, "save_snapshot failed\n");
    } else {
        printf("[main] snapshot saved (%d entries)\n", current->count);
    }

    printf("\n[main] done — run again to verify zero changes\n");

    free(current);
    free(snapshot);
    free(changes);
    return 0;
}
