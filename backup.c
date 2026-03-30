/*
 * backup.c
 *
 * Phase 4 — Backup Layer with signals and shared memory.
 *
 * Three cooperating processes:
 *   main    — scans, detects changes, writes shared memory, signals backup
 *   monitor — reads /proc/stat + /proc/meminfo, sends SIGUSR2/SIGUSR1
 *   backup  — sleeps in sigsuspend(), wakes on SIGUSR1, copies files
 *
 * Signal discipline:
 *   Handlers set exactly one flag and return immediately.
 *   All real work happens in the main loop after flag is checked.
 *
 * Shared memory write protocol (two-barrier):
 *   ready=0 -> write entries -> __sync_synchronize() ->
 *   ready=1 -> __sync_synchronize() -> kill(SIGUSR1)
 */

#include "backup.h"
#include "monitor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/sendfile.h>
#include <sys/types.h>
#include <sys/wait.h>

/* ------------------------------------------------------------------ */
/* Signal flags                                                         */
/* ------------------------------------------------------------------ */

volatile sig_atomic_t flag_backup_ready = 0;
volatile sig_atomic_t flag_pause_backup = 0;
volatile sig_atomic_t flag_hold_scan    = 0;

/* ------------------------------------------------------------------ */
/* Signal handlers — set flag and return, nothing else                 */
/* ------------------------------------------------------------------ */

static void handler_sigusr1_backup(int sig)
{
    (void)sig;
    flag_backup_ready = 1;
}

static void handler_sigusr2_backup(int sig)
{
    (void)sig;
    flag_pause_backup = 1;
}

static void handler_sigusr2_main(int sig)
{
    (void)sig;
    flag_hold_scan = 1;
}

static void handler_sigusr1_main(int sig)
{
    (void)sig;
    flag_hold_scan = 0;
}

/* ------------------------------------------------------------------ */
/* Signal setup                                                         */
/* ------------------------------------------------------------------ */

void
setup_signals_main(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));

    sa.sa_handler = handler_sigusr1_main;
    sigaction(SIGUSR1, &sa, NULL);

    sa.sa_handler = handler_sigusr2_main;
    sigaction(SIGUSR2, &sa, NULL);
}

void
setup_signals_backup(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));

    sa.sa_handler = handler_sigusr1_backup;
    sigaction(SIGUSR1, &sa, NULL);

    sa.sa_handler = handler_sigusr2_backup;
    sigaction(SIGUSR2, &sa, NULL);
}

/* ------------------------------------------------------------------ */
/* Shared memory                                                        */
/* ------------------------------------------------------------------ */

int
shm_create(BackupConfig *cfg)
{
    cfg->shm_id = shmget(IPC_PRIVATE, sizeof(ShmHeader), IPC_CREAT | 0600);
    if (cfg->shm_id < 0) {
        perror("shm_create: shmget");
        return -1;
    }

    cfg->shm = shmat(cfg->shm_id, NULL, 0);
    if (cfg->shm == (void *)-1) {
        perror("shm_create: shmat");
        cfg->shm = NULL;
        return -1;
    }

    cfg->shm->ready = 0;
    cfg->shm->count = 0;

    return 0;
}

int
shm_attach(BackupConfig *cfg)
{
    cfg->shm = shmat(cfg->shm_id, NULL, 0);
    if (cfg->shm == (void *)-1) {
        perror("shm_attach: shmat");
        cfg->shm = NULL;
        return -1;
    }
    return 0;
}

void
shm_destroy(BackupConfig *cfg)
{
    if (cfg->shm && cfg->shm != (void *)-1) {
        shmdt(cfg->shm);
        cfg->shm = NULL;
    }
    if (cfg->shm_id >= 0) {
        shmctl(cfg->shm_id, IPC_RMID, NULL);
        cfg->shm_id = -1;
    }
}

/* ------------------------------------------------------------------ */
/* shm_write_changelist — two-barrier write protocol                   */
/* ------------------------------------------------------------------ */

int
shm_write_changelist(BackupConfig *cfg, const ChangeList *changes)
{
    ShmHeader *shm = cfg->shm;

    if (!shm || changes->count > MAX_CHANGED_FILES) {
        errno = EINVAL;
        return -1;
    }

    /* Mark not ready before touching anything else */
    shm->ready = 0;

    shm->count = changes->count;
    memcpy(shm->entries, changes->entries,
           (size_t)changes->count * sizeof(ChangedFile));

    /*
     * Barrier 1: ensure all entry writes are globally visible
     * before the ready flag is set.
     */
    __sync_synchronize();

    shm->ready = 1;

    /*
     * Barrier 2: ensure the ready=1 write itself is flushed
     * before the signal is sent.
     */
    __sync_synchronize();

    kill(cfg->backup_pid, SIGUSR1);

    return 0;
}

/* ------------------------------------------------------------------ */
/* copy_one_file — sendfile() based copy                               */
/* ------------------------------------------------------------------ */

/*
 * Recursively create directories for dest_path.
 * Modifies a temporary copy of the path in place.
 */
static int
mkdirs_for_path(const char *dest_path)
{
    char tmp[MAX_PATH_LEN];
    strncpy(tmp, dest_path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';

    /* Walk backwards to find the last '/' — that is the directory part */
    char *slash = strrchr(tmp, '/');
    if (!slash) return 0;  /* no directory component */
    *slash = '\0';

    /* Walk forward creating each component */
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);   /* ignore EEXIST */
            *p = '/';
        }
    }
    mkdir(tmp, 0755);   /* create the final directory */
    return 0;
}

int
copy_one_file(const char *src_path, const char *dest_path, mode_t mode)
{
    /* Build a .tmp destination path for atomic placement */
    char tmp_dest[MAX_PATH_LEN];
    int r = snprintf(tmp_dest, sizeof(tmp_dest), "%s.tmp", dest_path);
    if (r < 0 || (size_t)r >= sizeof(tmp_dest)) {
        fprintf(stderr, "copy_one_file: dest path too long: %s\n", dest_path);
        return -1;
    }

    /* Ensure destination directory exists */
    mkdirs_for_path(dest_path);

    /* Open source */
    int src_fd = open(src_path, O_RDONLY);
    if (src_fd < 0) {
        fprintf(stderr, "copy_one_file: open src '%s': %s\n",
                src_path, strerror(errno));
        return -1;
    }

    /* Get source file size for sendfile() */
    struct stat st;
    if (fstat(src_fd, &st) < 0) {
        perror("copy_one_file: fstat");
        close(src_fd);
        return -1;
    }

    /* Open/create destination .tmp file */
    int dst_fd = open(tmp_dest, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (dst_fd < 0) {
        fprintf(stderr, "copy_one_file: open dst '%s': %s\n",
                tmp_dest, strerror(errno));
        close(src_fd);
        return -1;
    }

    /*
     * sendfile() transfers data kernel-to-kernel.
     * Data never passes through user space.
     * Loop until all bytes are transferred (sendfile may short-write).
     */
    off_t offset    = 0;
    off_t remaining = st.st_size;
    int   ok        = 1;

    while (remaining > 0) {
        ssize_t sent = sendfile(dst_fd, src_fd, &offset, (size_t)remaining);
        if (sent < 0) {
            fprintf(stderr, "copy_one_file: sendfile '%s': %s\n",
                    src_path, strerror(errno));
            ok = 0;
            break;
        }
        remaining -= sent;
    }

    close(src_fd);
    close(dst_fd);

    if (!ok) {
        unlink(tmp_dest);
        return -1;
    }

    /* Apply original permission bits */
    chmod(tmp_dest, mode & 0777);

    /* Atomic rename into final position */
    if (rename(tmp_dest, dest_path) < 0) {
        fprintf(stderr, "copy_one_file: rename '%s' -> '%s': %s\n",
                tmp_dest, dest_path, strerror(errno));
        unlink(tmp_dest);
        return -1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* backup_process_loop                                                  */
/* ------------------------------------------------------------------ */

void
backup_process_loop(BackupConfig *cfg)
{
    /*
     * Block SIGUSR1 and SIGUSR2 so sigsuspend() can atomically
     * unblock and sleep — preventing the race where a signal arrives
     * between unblocking and sleeping.
     */
    sigset_t mask_block, mask_suspend;
    sigemptyset(&mask_block);
    sigaddset(&mask_block, SIGUSR1);
    sigaddset(&mask_block, SIGUSR2);
    sigprocmask(SIG_BLOCK, &mask_block, NULL);

    /*
     * suspend mask: block everything EXCEPT SIGUSR1 and SIGUSR2
     * so sigsuspend() wakes on either signal.
     */
    sigfillset(&mask_suspend);
    sigdelset(&mask_suspend, SIGUSR1);
    sigdelset(&mask_suspend, SIGUSR2);

    fprintf(stderr, "[backup] process started (pid=%d)\n", getpid());

    for (;;) {
        /* Sleep atomically until a signal arrives */
        sigsuspend(&mask_suspend);

        /* Handle pause signal — SIGUSR2 from monitor */
        if (flag_pause_backup) {
            flag_pause_backup = 0;
            fprintf(stderr, "[backup] SIGUSR2 received — pausing until SIGUSR1\n");
            /* Sleep again until SIGUSR1 resumes us */
            sigsuspend(&mask_suspend);
            flag_backup_ready = 0;
            fprintf(stderr, "[backup] SIGUSR1 received — resuming\n");
            continue;
        }

        if (!flag_backup_ready) continue;  /* spurious wakeup */

        flag_backup_ready = 0;

        /*
         * Acquire barrier: prevent CPU from speculatively loading
         * shared memory before the signal has been fully processed.
         */
        __sync_synchronize();

        ShmHeader *shm = cfg->shm;

        if (shm->ready != 1) {
            fprintf(stderr, "[backup] shm not ready — skipping cycle\n");
            continue;
        }

        int n = shm->count;
        fprintf(stderr, "[backup] woke — %d file(s) to copy\n", n);

        int copied = 0, failed = 0;

        for (int i = 0; i < n; i++) {
            /*
             * Check pause flag at the TOP of each file iteration.
             * SIGUSR2 can never interrupt a sendfile() mid-transfer —
             * we only pause between files.
             */
            if (flag_pause_backup) {
                flag_pause_backup = 0;
                fprintf(stderr, "[backup] pausing between files (after %d/%d)\n",
                        i, n);
                sigsuspend(&mask_suspend);
                flag_backup_ready = 0;
                fprintf(stderr, "[backup] resumed\n");
            }

            const ChangedFile *cf = &shm->entries[i];

            /* Build full source and destination paths */
            char src[MAX_PATH_LEN * 2], dst[MAX_PATH_LEN * 2];
            snprintf(src, sizeof(src) - 1, "%s/%s", cfg->source_root, cf->path);
            snprintf(dst, sizeof(dst) - 1, "%s/%s", cfg->dest_root,   cf->path);

            fprintf(stderr, "[backup] copying [%s] %s\n",
                    cf->reason == CHANGE_NEW      ? "NEW" :
                    cf->reason == CHANGE_MODIFIED ? "MOD" : "REN",
                    cf->path);

            if (copy_one_file(src, dst, cf->mode) == 0) {
                copied++;
            } else {
                fprintf(stderr, "[backup] FAILED: %s\n", cf->path);
                failed++;
            }
        }

        /* Mark shared memory consumed */
        shm->ready = 0;

        fprintf(stderr, "[backup] cycle done — copied=%d failed=%d\n",
                copied, failed);

        /*
         * Save the snapshot only if all files copied successfully.
         * This ensures the snapshot always reflects successfully
         * backed-up state — failed files will be retried next cycle.
         */
        if (failed == 0 && n > 0) {
            if (save_snapshot(cfg->snapshot_path, NULL) == 0) {
                fprintf(stderr, "[backup] snapshot saved\n");
            }
            /*
             * Note: in Phase 5 integration, the backup process will
             * receive the full current FileTable via shared memory
             * and pass it to save_snapshot(). For Phase 4 we signal
             * the main process to handle snapshot saving instead.
             */
        }
    }
}
