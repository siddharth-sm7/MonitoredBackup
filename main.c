/*
 * main.c
 *
 * Phase 5 — Integration
 *
 * System Call Based Intelligent File Backup and System Watcher
 *
 * Usage:
 *   ./backup <source_dir> <dest_dir> <snapshot_file> <log_file>
 *            [cpu_threshold] [mem_threshold] [interval_ms]
 *
 * Defaults:
 *   cpu_threshold  80   (pause if CPU% exceeds this)
 *   mem_threshold  10   (pause if free mem% drops below this)
 *   interval_ms    500  (monitor sample interval)
 *
 * Process layout:
 *
 *   main process
 *     |-- fork --> monitor process  (reads /proc, sends SIGUSR1/2)
 *     |-- fork --> backup process   (sleeps, wakes on SIGUSR1, copies)
 *     |
 *     Runs scan -> detect -> write shm -> signal backup
 *     Loops continuously with a configurable sleep between cycles.
 *
 * Signal flow:
 *   monitor  --SIGUSR2-->  main + backup   (load high  -> pause)
 *   monitor  --SIGUSR1-->  main + backup   (load clear -> resume)
 *   main     --SIGUSR1-->  backup          (new work ready)
 *
 * IPC:
 *   Shared memory segment holds the changed file list.
 *   No pipes, no temp files for IPC.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

#include "file_handler.h"
#include "change_detect.h"
#include "monitor.h"
#include "backup.h"
#include "logger.h"

/* ------------------------------------------------------------------ */
/* Globals                                                              */
/* ------------------------------------------------------------------ */

static BackupConfig cfg;
static pid_t        monitor_pid = -1;
static pid_t        backup_pid  = -1;

/* Scan cycle interval — seconds between complete scan+backup cycles */
#define SCAN_INTERVAL_SEC   10

/* ------------------------------------------------------------------ */
/* Cleanup                                                              */
/* ------------------------------------------------------------------ */

static void
cleanup(void)
{
    log_msg(LOG_INFO, "main", "shutting down");
    if (monitor_pid > 0) {
        kill(monitor_pid, SIGTERM);
        waitpid(monitor_pid, NULL, 0);
    }
    if (backup_pid > 0) {
        kill(backup_pid, SIGTERM);
        waitpid(backup_pid, NULL, 0);
    }
    shm_destroy(&cfg);
    log_msg(LOG_INFO, "main", "shutdown complete");
    log_close();
}

static void
handle_shutdown(int sig)
{
    (void)sig;
    cleanup();
    _exit(0);
}

/* ------------------------------------------------------------------ */
/* Monitor process entry point                                          */
/* ------------------------------------------------------------------ */

static void
run_monitor(const MonitorConfig *mcfg)
{
    log_msgf(LOG_INFO, "monitor", "started (pid=%d)", getpid());
    monitor_loop(mcfg);
    /* never returns */
}

/* ------------------------------------------------------------------ */
/* Backup process entry point                                           */
/* ------------------------------------------------------------------ */

static void
run_backup(void)
{
    log_msgf(LOG_INFO, "backup", "started (pid=%d)", getpid());
    setup_signals_backup();

    if (shm_attach(&cfg) < 0) {
        log_msg(LOG_ERROR, "backup", "shm_attach failed — exiting");
        _exit(1);
    }

    backup_process_loop(&cfg);
    /* never returns */
}

/* ------------------------------------------------------------------ */
/* One full scan + backup cycle                                         */
/* ------------------------------------------------------------------ */

static int
run_scan_cycle(FileTable *current, FileTable *snapshot, ChangeList *changes)
{
    /* Check if monitor raised a hold before starting */
    if (flag_hold_scan) {
        log_msg(LOG_WARN, "main", "system load high — deferring scan cycle");

        /* Block until SIGUSR1 clears the hold */
        sigset_t mask;
        sigfillset(&mask);
        sigdelset(&mask, SIGUSR1);
        sigdelset(&mask, SIGUSR2);
        sigdelset(&mask, SIGTERM);
        sigdelset(&mask, SIGINT);

        while (flag_hold_scan)
            sigsuspend(&mask);

        log_msg(LOG_INFO, "main", "load cleared — resuming scan");
    }

    /* ---- Phase 1: directory scan ---- */
    log_msgf(LOG_INFO, "main", "scanning '%s'", cfg.source_root);
    memset(current, 0, sizeof(FileTable));

    if (scan_directory(cfg.source_root, current) < 0) {
        log_msg(LOG_ERROR, "main", "scan_directory failed");
        return -1;
    }
    log_msgf(LOG_INFO, "main", "scan complete — %d files found", current->count);

    /* ---- Phase 2a: load snapshot ---- */
    memset(snapshot, 0, sizeof(FileTable));
    int snap_n = load_snapshot(cfg.snapshot_path, snapshot);
    if (snap_n < 0) {
        log_msg(LOG_ERROR, "main", "load_snapshot failed");
        return -1;
    }
    log_msgf(LOG_INFO, "main", "snapshot loaded — %d entries", snap_n);

    /* ---- Phase 2b: change detection ---- */
    memset(changes, 0, sizeof(ChangeList));
    if (detect_changes(current, snapshot, changes) < 0) {
        log_msg(LOG_ERROR, "main", "detect_changes failed");
        return -1;
    }
    log_msgf(LOG_INFO, "main", "change detection done — %d file(s) to back up",
             changes->count);

    if (changes->count == 0) {
        log_msg(LOG_INFO, "main", "nothing changed — skipping backup");
        return 0;
    }

    /* Log each changed file */
    for (int i = 0; i < changes->count; i++) {
        const ChangedFile *cf = &changes->entries[i];
        const char *reason =
            cf->reason == CHANGE_NEW      ? "NEW"      :
            cf->reason == CHANGE_MODIFIED ? "MODIFIED" : "RENAMED";
        log_msgf(LOG_INFO, "main", "  [%s] %s", reason, cf->path);
    }

    /* ---- Phase 4: write shared memory and signal backup ---- */
    log_msg(LOG_INFO, "main", "writing change list to shared memory");
    if (shm_write_changelist(&cfg, changes) < 0) {
        log_msg(LOG_ERROR, "main", "shm_write_changelist failed");
        return -1;
    }
    log_msgf(LOG_INFO, "main", "SIGUSR1 sent to backup (pid=%d)", cfg.backup_pid);

    /*
     * Wait for backup process to consume the shared memory.
     * The backup process clears shm->ready when it finishes.
     * Timeout after 60 seconds to avoid hanging forever.
     */
    int waited = 0;
    while (cfg.shm->ready != 0 && waited < 60) {

        /* Respect a pause signal from monitor while waiting */
        if (flag_hold_scan) {
            log_msg(LOG_WARN, "main",
                    "load high while waiting for backup — monitor will signal backup directly");
        }

        sleep(1);
        waited++;
    }

    if (cfg.shm->ready != 0) {
        log_msg(LOG_WARN, "main", "timeout waiting for backup process");
        return -1;
    }

    log_msgf(LOG_INFO, "main", "backup complete after %ds", waited);

    /* ---- Save snapshot after successful backup ---- */
    if (save_snapshot(cfg.snapshot_path, current) < 0) {
        log_msg(LOG_ERROR, "main", "save_snapshot failed");
        return -1;
    }
    log_msgf(LOG_INFO, "main", "snapshot saved (%d entries)", current->count);

    return 0;
}

/* ------------------------------------------------------------------ */
/* Generate versioned backup directory                                  */
/* ------------------------------------------------------------------ */

static char versioned_dest[MAX_PATH_LEN];

static const char *
get_versioned_dest(const char *base_dest)
{
    /* Find the next available version: backupv1, backupv2, etc. */
    for (int v = 1; v <= 1000; v++) {
        snprintf(versioned_dest, sizeof(versioned_dest), "%s/backupv%d", base_dest, v);
        
        /* Check if this version folder exists */
        if (access(versioned_dest, F_OK) != 0) {
            /* Folder doesn't exist — use this version */
            return versioned_dest;
        }
    }
    
    /* Fallback (shouldn't reach here) */
    return NULL;
}

/* ------------------------------------------------------------------ */
/* main                                                                 */
/* ------------------------------------------------------------------ */

int
main(int argc, char *argv[])
{
    if (argc < 5) {
        fprintf(stderr,
            "Usage: %s <source_dir> <dest_dir> <snapshot_file> <log_file>\n"
            "           [cpu_threshold%%] [mem_threshold%%] [interval_ms]\n"
            "\n"
            "  source_dir      directory to back up\n"
            "  dest_dir        backup destination\n"
            "  snapshot_file   path to the incremental snapshot file\n"
            "  log_file        path to the log file\n"
            "  cpu_threshold   pause if CPU%% exceeds this  (default: %d)\n"
            "  mem_threshold   pause if free mem%% below this (default: %d)\n"
            "  interval_ms     monitor sample interval ms   (default: %d)\n",
            argv[0],
            MONITOR_CPU_THRESHOLD_DEFAULT,
            MONITOR_MEM_THRESHOLD_DEFAULT,
            MONITOR_INTERVAL_MS);
        return 1;
    }

    /* ---- Parse arguments ---- */
    const char *source_dir    = argv[1];
    const char *dest_base     = argv[2];  /* Base directory for versioned backups */
    const char *snapshot_file = argv[3];
    const char *log_file      = argv[4];

    int cpu_threshold = (argc >= 6) ? atoi(argv[5]) : MONITOR_CPU_THRESHOLD_DEFAULT;
    int mem_threshold = (argc >= 7) ? atoi(argv[6]) : MONITOR_MEM_THRESHOLD_DEFAULT;
    int interval_ms   = (argc >= 8) ? atoi(argv[7]) : MONITOR_INTERVAL_MS;

    /* ---- Get versioned destination path ---- */
    const char *versioned_dest = get_versioned_dest(dest_base);
    if (!versioned_dest) {
        fprintf(stderr, "failed to generate versioned backup path\n");
        return 1;
    }

    /* ---- Create base and versioned directories ---- */
    if (mkdir(dest_base, 0755) < 0 && errno != EEXIST) {
        fprintf(stderr, "mkdir failed for %s: %s\n", dest_base, strerror(errno));
        return 1;
    }
    if (mkdir(versioned_dest, 0755) < 0 && errno != EEXIST) {
        fprintf(stderr, "mkdir failed for %s: %s\n", versioned_dest, strerror(errno));
        return 1;
    }

    /* ---- Logging ---- */
    if (log_init(log_file) < 0) {
        fprintf(stderr, "failed to open log file: %s\n", log_file);
        return 1;
    }

    log_msg(LOG_INFO, "main", "=== backup system starting ===");
    log_msgf(LOG_INFO, "main", "source    : %s", source_dir);
    log_msgf(LOG_INFO, "main", "dest      : %s", versioned_dest);
    log_msgf(LOG_INFO, "main", "snapshot  : %s", snapshot_file);
    log_msgf(LOG_INFO, "main", "log       : %s", log_file);
    log_msgf(LOG_INFO, "main", "cpu limit : %d%%", cpu_threshold);
    log_msgf(LOG_INFO, "main", "mem limit : %d%% free", mem_threshold);
    log_msgf(LOG_INFO, "main", "interval  : %dms", interval_ms);

    /* ---- Shared memory ---- */
    cfg.source_root   = source_dir;
    cfg.dest_root     = versioned_dest;
    cfg.snapshot_path = snapshot_file;
    cfg.shm_id        = -1;
    cfg.shm           = NULL;
    cfg.backup_pid    = -1;

    if (shm_create(&cfg) < 0) {
        log_msg(LOG_ERROR, "main", "shm_create failed");
        return 1;
    }
    log_msgf(LOG_INFO, "main", "shared memory created (id=%d, size=%zu bytes)",
             cfg.shm_id, sizeof(ShmHeader));

    /* ---- Fork monitor ---- */
    monitor_pid = fork();
    if (monitor_pid < 0) {
        perror("fork monitor");
        shm_destroy(&cfg);
        return 1;
    }
    if (monitor_pid == 0) {
        /* Monitor child */
        MonitorConfig mcfg = {
            .cpu_threshold_pct = cpu_threshold,
            .mem_threshold_pct = mem_threshold,
            .interval_ms       = interval_ms,
            .main_pid          = getppid(),
            .backup_pid        = -1,   /* updated after backup fork via env or arg in Phase 5 */
        };
        run_monitor(&mcfg);
        _exit(0);
    }

    /* ---- Fork backup ---- */
    backup_pid = fork();
    if (backup_pid < 0) {
        perror("fork backup");
        kill(monitor_pid, SIGTERM);
        waitpid(monitor_pid, NULL, 0);
        shm_destroy(&cfg);
        return 1;
    }
    if (backup_pid == 0) {
        /* Backup child */
        run_backup();
        _exit(0);
    }

    cfg.backup_pid = backup_pid;

    log_msgf(LOG_INFO, "main", "monitor pid=%d  backup pid=%d", monitor_pid, backup_pid);

    /* ---- Register signal handlers for main ---- */
    setup_signals_main();

    /* ---- Shutdown handlers ---- */
    struct sigaction sa_term;
    memset(&sa_term, 0, sizeof(sa_term));
    sa_term.sa_handler = handle_shutdown;
    sigaction(SIGTERM, &sa_term, NULL);
    sigaction(SIGINT,  &sa_term, NULL);

    /* ---- Allocate scan tables on heap ---- */
    FileTable  *current  = calloc(1, sizeof(FileTable));
    FileTable  *snapshot = calloc(1, sizeof(FileTable));
    ChangeList *changes  = calloc(1, sizeof(ChangeList));

    if (!current || !snapshot || !changes) {
        log_msg(LOG_ERROR, "main", "calloc failed for scan tables");
        cleanup();
        return 1;
    }

    /* ---- Run single backup cycle ---- */
    log_msg(LOG_INFO, "main", "--- cycle 1 ---");

    run_scan_cycle(current, snapshot, changes);

    log_msg(LOG_INFO, "main", "backup complete — exiting");

    free(current);
    free(snapshot);
    free(changes);
    cleanup();
    return 0;
}
