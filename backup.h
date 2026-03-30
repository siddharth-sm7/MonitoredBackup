#ifndef BACKUP_H
#define BACKUP_H

#include "change_detect.h"
#include <sys/types.h>
#include <signal.h>

/* ------------------------------------------------------------------ */
/* Shared memory layout                                                 */
/* ------------------------------------------------------------------ */

/*
 * The shared memory segment begins with this header at offset 0.
 * ready is written LAST by the main process and checked FIRST by
 * the backup process — the two-barrier protocol ensures visibility.
 */
typedef struct {
    volatile sig_atomic_t ready;              /* 0 = being written, 1 = safe to read */
    int                   count;              /* number of file entries that follow   */
    ChangedFile           entries[MAX_CHANGED_FILES]; /* changed file list            */
} ShmHeader;

/* ------------------------------------------------------------------ */
/* Configuration                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *source_root;      /* root of directory being backed up    */
    const char *dest_root;        /* root of backup destination           */
    const char *snapshot_path;    /* path to snapshot file                */
    pid_t       backup_pid;       /* PID of backup child process          */
    int         shm_id;           /* shmget() id                          */
    ShmHeader  *shm;              /* attached shared memory pointer        */
} BackupConfig;

/* ------------------------------------------------------------------ */
/* Signal flags — set by handlers, read by main loops                  */
/* ------------------------------------------------------------------ */

/*
 * These are defined in backup.c and declared extern here so
 * test_phase4.c can inspect them.
 */
extern volatile sig_atomic_t flag_backup_ready;  /* SIGUSR1 in backup process  */
extern volatile sig_atomic_t flag_pause_backup;  /* SIGUSR2 in backup process  */
extern volatile sig_atomic_t flag_hold_scan;     /* SIGUSR2 in main process    */

/* ------------------------------------------------------------------ */
/* Shared memory API                                                    */
/* ------------------------------------------------------------------ */

/*
 * shm_create()
 * Allocate and attach a shared memory segment large enough for ShmHeader.
 * Stores shm_id and shm pointer in cfg.
 * Returns 0 on success, -1 on error.
 */
int shm_create(BackupConfig *cfg);

/*
 * shm_attach()
 * Attach an already-created segment (called in forked child).
 * Returns 0 on success, -1 on error.
 */
int shm_attach(BackupConfig *cfg);

/*
 * shm_write_changelist()
 * Write a ChangeList into shared memory using the two-barrier protocol:
 *   ready=0 -> write entries -> barrier -> ready=1 -> barrier -> kill()
 * Returns 0 on success, -1 on error.
 */
int shm_write_changelist(BackupConfig *cfg, const ChangeList *changes);

/*
 * shm_destroy()
 * Detach and remove the shared memory segment.
 */
void shm_destroy(BackupConfig *cfg);

/* ------------------------------------------------------------------ */
/* Signal setup                                                         */
/* ------------------------------------------------------------------ */

/*
 * setup_signals_main()
 * Register SIGUSR1 and SIGUSR2 handlers for the main process.
 * Handlers set flag_hold_scan only.
 */
void setup_signals_main(void);

/*
 * setup_signals_backup()
 * Register SIGUSR1 and SIGUSR2 handlers for the backup process.
 * Handlers set flag_backup_ready and flag_pause_backup only.
 */
void setup_signals_backup(void);

/* ------------------------------------------------------------------ */
/* Backup process                                                       */
/* ------------------------------------------------------------------ */

/*
 * backup_process_loop()
 * Entry point for the forked backup process. Never returns normally.
 *
 * Loop:
 *   sigsuspend() -> check flag_backup_ready -> read shm -> per-file:
 *     check flag_pause_backup -> mkdir -> open -> sendfile -> chmod -> rename
 *   -> save_snapshot() -> sigsuspend()
 */
void backup_process_loop(BackupConfig *cfg);

/*
 * copy_one_file()
 * Copy a single file from src_path to dest_path using sendfile().
 * Creates dest directory if needed.
 * Applies original mode with chmod().
 * Uses rename() from a .tmp file for atomic placement.
 * Returns 0 on success, -1 on error.
 */
int copy_one_file(const char *src_path,
                  const char *dest_path,
                  mode_t      mode);

#endif /* BACKUP_H */
