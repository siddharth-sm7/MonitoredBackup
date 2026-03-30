/*
 * logger.c
 *
 * Timestamped logging via write() to a raw file descriptor.
 * clock_gettime() provides the timestamp — no stdio used.
 */

#include "logger.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

static int log_fd = -1;   /* file descriptor for the log file */

/* ------------------------------------------------------------------ */

int
log_init(const char *path)
{
    log_fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (log_fd < 0) {
        perror("log_init: open");
        return -1;
    }
    return 0;
}

void
log_close(void)
{
    if (log_fd >= 0) {
        close(log_fd);
        log_fd = -1;
    }
}

/* ------------------------------------------------------------------ */

void
log_msg(char level, const char *proc, const char *msg)
{
    /*
     * Build the log line entirely on the stack, then emit with a
     * single write() call — no stdio buffering, no malloc.
     *
     * Format: [YYYY-MM-DD HH:MM:SS] [L] [proc  ] message\n
     */
    char buf[1024];

    /* Timestamp via clock_gettime -> localtime */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);

    struct tm tm_info;
    localtime_r(&ts.tv_sec, &tm_info);

    char time_buf[24];
    strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", &tm_info);

    int n = snprintf(buf, sizeof(buf),
                     "[%s] [%c] [%-7s] %s\n",
                     time_buf, level, proc, msg);

    if (n <= 0) return;
    if ((size_t)n >= sizeof(buf)) n = sizeof(buf) - 1;

    /* Write to log file */
    if (log_fd >= 0)
        write(log_fd, buf, (size_t)n);

    /* Mirror to stderr */
    write(STDERR_FILENO, buf, (size_t)n);
}

void
log_msgf(char level, const char *proc, const char *fmt, ...)
{
    char msg[896];   /* leaves room for the timestamp prefix */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    log_msg(level, proc, msg);
}
