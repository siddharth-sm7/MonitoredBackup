/*
 * monitor.c
 *
 * Phase 3 — System Monitoring Layer
 *
 * Runs in the dedicated monitor process. Each cycle performs exactly
 * four logical kernel operations:
 *
 *   1. open() + read() + close() on /proc/stat  — sample 1
 *   2. nanosleep()                               — measurement interval
 *   3. open() + read() + close() on /proc/stat  — sample 2
 *   4. open() + read() + close() on /proc/meminfo
 *
 * CPU% and free memory% are computed entirely in user space.
 * If either threshold is crossed, kill() sends SIGUSR2 to main
 * and backup processes. When load clears, SIGUSR1 resumes them.
 *
 * No stdio is used for /proc reads. All I/O is raw system calls.
 */

#include "monitor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* /proc read buffer                                                    */
/* ------------------------------------------------------------------ */

/*
 * /proc/stat and /proc/meminfo are small virtual files.
 * 4 KB is more than enough for either.
 */
#define PROC_BUF_SIZE   4096

/* ------------------------------------------------------------------ */
/* read_cpu_stat                                                        */
/* ------------------------------------------------------------------ */

int
read_cpu_stat(CpuStat *out)
{
    if (!out) { errno = EINVAL; return -1; }

    int fd = open("/proc/stat", O_RDONLY);
    if (fd < 0) {
        perror("monitor: open /proc/stat");
        return -1;
    }

    char buf[PROC_BUF_SIZE];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);

    if (n <= 0) {
        perror("monitor: read /proc/stat");
        return -1;
    }
    buf[n] = '\0';

    /*
     * First line format:
     *   cpu  user nice system idle iowait irq softirq ...
     *
     * sscanf parses directly from the buffer — no extra allocation.
     */
    int matched = sscanf(buf,
        "cpu  %llu %llu %llu %llu %llu %llu %llu",
        &out->user,
        &out->nice,
        &out->system,
        &out->idle,
        &out->iowait,
        &out->irq,
        &out->softirq);

    if (matched < 7) {
        fprintf(stderr, "monitor: failed to parse /proc/stat (matched %d)\n",
                matched);
        return -1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* compute_cpu_pct                                                      */
/* ------------------------------------------------------------------ */

int
compute_cpu_pct(const CpuStat *before, const CpuStat *after)
{
    if (!before || !after) return -1;

    /*
     * Total jiffies elapsed over the interval.
     */
    unsigned long long total_before =
        before->user + before->nice + before->system + before->idle +
        before->iowait + before->irq + before->softirq;

    unsigned long long total_after =
        after->user + after->nice + after->system + after->idle +
        after->iowait + after->irq + after->softirq;

    unsigned long long total_delta = total_after - total_before;

    if (total_delta == 0) return 0;  /* no ticks elapsed — avoid div/0 */

    /*
     * Idle jiffies elapsed.
     * iowait is counted as idle for CPU scheduling purposes.
     */
    unsigned long long idle_delta =
        (after->idle + after->iowait) - (before->idle + before->iowait);

    /*
     * CPU usage % = (active / total) * 100
     */
    unsigned long long active_delta = total_delta - idle_delta;
    int cpu_pct = (int)((active_delta * 100ULL) / total_delta);

    return cpu_pct;
}

/* ------------------------------------------------------------------ */
/* read_mem_free_pct                                                    */
/* ------------------------------------------------------------------ */

int
read_mem_free_pct(void)
{
    int fd = open("/proc/meminfo", O_RDONLY);
    if (fd < 0) {
        perror("monitor: open /proc/meminfo");
        return -1;
    }

    char buf[PROC_BUF_SIZE];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);

    if (n <= 0) {
        perror("monitor: read /proc/meminfo");
        return -1;
    }
    buf[n] = '\0';

    /*
     * Parse MemTotal and MemAvailable from the buffer in user space.
     *
     * /proc/meminfo format (relevant lines):
     *   MemTotal:       16384000 kB
     *   MemFree:         1234567 kB
     *   MemAvailable:    5678901 kB
     *
     * We use MemAvailable (not MemFree) because it accounts for
     * reclaimable caches — a more accurate picture of usable memory.
     */
    unsigned long long mem_total     = 0;
    unsigned long long mem_available = 0;

    char *p = buf;
    char *end = buf + n;

    while (p < end) {
        /* Find newline */
        char *nl = memchr(p, '\n', (size_t)(end - p));
        if (nl) *nl = '\0';

        if (strncmp(p, "MemTotal:", 9) == 0) {
            sscanf(p + 9, " %llu", &mem_total);
        } else if (strncmp(p, "MemAvailable:", 13) == 0) {
            sscanf(p + 13, " %llu", &mem_available);
        }

        if (mem_total && mem_available) break;  /* found both — stop early */

        p = nl ? nl + 1 : end;
    }

    if (mem_total == 0) {
        fprintf(stderr, "monitor: could not parse MemTotal from /proc/meminfo\n");
        return -1;
    }

    int free_pct = (int)((mem_available * 100ULL) / mem_total);
    return free_pct;
}

/* ------------------------------------------------------------------ */
/* sample_system_load                                                   */
/* ------------------------------------------------------------------ */

int
sample_system_load(const MonitorConfig *cfg, SystemLoad *out)
{
    if (!cfg || !out) { errno = EINVAL; return -1; }

    /* Sample 1 */
    CpuStat before;
    if (read_cpu_stat(&before) < 0) return -1;

    /* nanosleep for measurement interval */
    struct timespec ts;
    ts.tv_sec  = cfg->interval_ms / 1000;
    ts.tv_nsec = (long)(cfg->interval_ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);

    /* Sample 2 */
    CpuStat after;
    if (read_cpu_stat(&after) < 0) return -1;

    /* Memory */
    int mem_free = read_mem_free_pct();
    if (mem_free < 0) return -1;

    out->cpu_pct      = compute_cpu_pct(&before, &after);
    out->mem_free_pct = mem_free;

    return 0;
}

/* ------------------------------------------------------------------ */
/* monitor_loop                                                         */
/* ------------------------------------------------------------------ */

void
monitor_loop(const MonitorConfig *cfg)
{
    int load_signalled = 0;   /* 1 if we have already sent SIGUSR2 */

    for (;;) {
        SystemLoad load;
        if (sample_system_load(cfg, &load) < 0) {
            /* Non-fatal — log and retry next cycle */
            fprintf(stderr, "monitor: sample failed, retrying\n");
            continue;
        }

        int high_load = (load.cpu_pct      >  cfg->cpu_threshold_pct) ||
                        (load.mem_free_pct <  cfg->mem_threshold_pct);

        if (high_load && !load_signalled) {
            /*
             * Load just crossed threshold — send SIGUSR2 to both
             * main and backup processes to pause backup activity.
             */
            fprintf(stderr,
                    "monitor: HIGH LOAD (cpu=%d%% mem_free=%d%%) — "
                    "sending SIGUSR2\n",
                    load.cpu_pct, load.mem_free_pct);

            if (cfg->main_pid > 0)
                kill(cfg->main_pid,   SIGUSR2);
            if (cfg->backup_pid > 0)
                kill(cfg->backup_pid, SIGUSR2);

            load_signalled = 1;

        } else if (!high_load && load_signalled) {
            /*
             * Load has cleared — send SIGUSR1 to resume backup.
             */
            fprintf(stderr,
                    "monitor: load cleared (cpu=%d%% mem_free=%d%%) — "
                    "sending SIGUSR1\n",
                    load.cpu_pct, load.mem_free_pct);

            if (cfg->main_pid > 0)
                kill(cfg->main_pid,   SIGUSR1);
            if (cfg->backup_pid > 0)
                kill(cfg->backup_pid, SIGUSR1);

            load_signalled = 0;
        }
        /* else: load state unchanged — no signal sent */
    }
}

/* ------------------------------------------------------------------ */
/* print_system_load                                                    */
/* ------------------------------------------------------------------ */

void
print_system_load(const SystemLoad *load, const MonitorConfig *cfg)
{
    printf("CPU usage : %3d%%  (threshold: >%d%%  — %s)\n",
           load->cpu_pct,
           cfg->cpu_threshold_pct,
           load->cpu_pct > cfg->cpu_threshold_pct ? "HOLD" : "OK");

    printf("Mem free  : %3d%%  (threshold: <%d%%  — %s)\n",
           load->mem_free_pct,
           cfg->mem_threshold_pct,
           load->mem_free_pct < cfg->mem_threshold_pct ? "HOLD" : "OK");
}
