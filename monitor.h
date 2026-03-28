#ifndef MONITOR_H
#define MONITOR_H

#include <sys/types.h>

/* ------------------------------------------------------------------ */
/* Thresholds                                                           */
/* ------------------------------------------------------------------ */

/*
 * Default CPU usage threshold (percent, 0-100).
 * If CPU usage exceeds this, the monitor signals a hold.
 */
#define MONITOR_CPU_THRESHOLD_DEFAULT   80

/*
 * Default minimum free memory threshold (percent, 0-100).
 * If free memory drops below this, the monitor signals a hold.
 */
#define MONITOR_MEM_THRESHOLD_DEFAULT   10

/*
 * Interval between the two /proc/stat reads in milliseconds.
 */
#define MONITOR_INTERVAL_MS             500

/* ------------------------------------------------------------------ */
/* Configuration                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    int   cpu_threshold_pct;   /* signal hold if CPU usage exceeds this   */
    int   mem_threshold_pct;   /* signal hold if free mem drops below this */
    int   interval_ms;         /* sleep between /proc/stat samples (ms)   */
    pid_t main_pid;            /* PID to send signals to                  */
    pid_t backup_pid;          /* PID to send signals to                  */
} MonitorConfig;

/* ------------------------------------------------------------------ */
/* CPU stat snapshot                                                    */
/* ------------------------------------------------------------------ */

/*
 * One reading of /proc/stat aggregate CPU counters (jiffies).
 */
typedef struct {
    unsigned long long user;
    unsigned long long nice;
    unsigned long long system;
    unsigned long long idle;
    unsigned long long iowait;
    unsigned long long irq;
    unsigned long long softirq;
} CpuStat;

/*
 * Result of one full monitor sample.
 */
typedef struct {
    int cpu_pct;      /* 0-100 */
    int mem_free_pct; /* 0-100 */
} SystemLoad;

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

/*
 * read_cpu_stat()
 * Open /proc/stat, read first cpu line, parse counters, close.
 * Returns 0 on success, -1 on error.
 */
int read_cpu_stat(CpuStat *out);

/*
 * read_mem_free_pct()
 * Open /proc/meminfo, read in one call, parse MemTotal + MemAvailable,
 * return free percentage (0-100), or -1 on error.
 */
int read_mem_free_pct(void);

/*
 * compute_cpu_pct()
 * Pure arithmetic: compute CPU usage % from two CpuStat samples.
 * No kernel calls.
 */
int compute_cpu_pct(const CpuStat *before, const CpuStat *after);

/*
 * monitor_loop()
 * Main loop run by the monitor process. Never returns normally.
 * Each cycle: sample1 -> nanosleep -> sample2 -> meminfo ->
 *             compute -> send SIGUSR2 if high, SIGUSR1 if recovered.
 */
void monitor_loop(const MonitorConfig *cfg);

/*
 * sample_system_load()
 * Take one complete load sample (two CPU reads + one mem read).
 * Used by the test driver to display a single reading.
 * Returns 0 on success, -1 on error.
 */
int sample_system_load(const MonitorConfig *cfg, SystemLoad *out);

/*
 * print_system_load()
 * Print a SystemLoad reading to stdout.
 */
void print_system_load(const SystemLoad *load, const MonitorConfig *cfg);

#endif /* MONITOR_H */
