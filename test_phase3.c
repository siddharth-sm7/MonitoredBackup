/*
 * test_phase3.c
 *
 * Phase 3 test driver — System Monitoring Layer.
 *
 * Usage:
 *   ./test_phase3 [cpu_threshold] [mem_threshold] [samples]
 *
 *   cpu_threshold  — pause if CPU% exceeds this    (default: 80)
 *   mem_threshold  — pause if free mem% below this (default: 10)
 *   samples        — number of readings to print   (default: 5)
 *
 * What this tests:
 *   - read_cpu_stat() reads /proc/stat correctly
 *   - compute_cpu_pct() produces a sensible 0-100 value
 *   - read_mem_free_pct() reads /proc/meminfo correctly
 *   - sample_system_load() ties both together with nanosleep()
 *
 * To stress-test threshold detection, run a CPU load in parallel:
 *   yes > /dev/null &
 *   ./test_phase3 50 5 10
 *   kill %1
 */

#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>

#include "monitor.h"

/* Track whether we received a signal during the test */
static volatile sig_atomic_t got_sigusr1 = 0;
static volatile sig_atomic_t got_sigusr2 = 0;

static void handle_usr1(int sig) { (void)sig; got_sigusr1 = 1; }
static void handle_usr2(int sig) { (void)sig; got_sigusr2 = 1; }

int main(int argc, char *argv[])
{
    MonitorConfig cfg = {
        .cpu_threshold_pct = MONITOR_CPU_THRESHOLD_DEFAULT,
        .mem_threshold_pct = MONITOR_MEM_THRESHOLD_DEFAULT,
        .interval_ms       = MONITOR_INTERVAL_MS,
        .main_pid          = getpid(),  /* signal ourselves for testing */
        .backup_pid        = -1,        /* no backup process in this test */
    };

    int samples = 5;

    if (argc >= 2) cfg.cpu_threshold_pct = atoi(argv[1]);
    if (argc >= 3) cfg.mem_threshold_pct = atoi(argv[2]);
    if (argc >= 4) samples               = atoi(argv[3]);

    /* Register signal handlers so we can detect SIGUSR1/2 in the test */
    struct sigaction sa1 = { .sa_handler = handle_usr1 };
    struct sigaction sa2 = { .sa_handler = handle_usr2 };
    sigaction(SIGUSR1, &sa1, NULL);
    sigaction(SIGUSR2, &sa2, NULL);

    printf("=== Phase 3: System Monitoring Layer ===\n");
    printf("CPU threshold : >%d%%\n", cfg.cpu_threshold_pct);
    printf("Mem threshold : <%d%% free\n", cfg.mem_threshold_pct);
    printf("Sample interval: %d ms\n", cfg.interval_ms);
    printf("Samples to take: %d\n\n", samples);

    int any_high = 0;

    for (int i = 0; i < samples; i++) {
        printf("--- Sample %d/%d ---\n", i + 1, samples);

        SystemLoad load;
        if (sample_system_load(&cfg, &load) < 0) {
            fprintf(stderr, "sample_system_load failed\n");
            return 1;
        }

        print_system_load(&load, &cfg);

        /* Simulate what monitor_loop() does: send signals based on load */
        int high = (load.cpu_pct      >  cfg.cpu_threshold_pct) ||
                   (load.mem_free_pct <  cfg.mem_threshold_pct);

        if (high) {
            any_high = 1;
            printf("  -> HIGH LOAD: would send SIGUSR2\n");
            kill(cfg.main_pid, SIGUSR2);
        } else {
            printf("  -> Normal load: no signal sent\n");
        }

        /* Check if we received any signals */
        if (got_sigusr2) {
            printf("  [signal received: SIGUSR2 — backup would pause]\n");
            got_sigusr2 = 0;
        }
        if (got_sigusr1) {
            printf("  [signal received: SIGUSR1 — backup would resume]\n");
            got_sigusr1 = 0;
        }

        printf("\n");
    }

    printf("=== Summary ===\n");
    printf("High-load samples detected: %s\n", any_high ? "YES" : "NO (system idle)");
    printf("\nTo test threshold triggering, run before this test:\n");
    printf("  yes > /dev/null &   # spike CPU\n");
    printf("  ./test_phase3 50    # lower threshold to 50%%\n");
    printf("  kill %%1\n");

    return 0;
}
