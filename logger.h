#ifndef LOGGER_H
#define LOGGER_H

#include <unistd.h>

/*
 * logger.h
 *
 * Async-signal-safe timestamped logging using write() to a raw fd.
 * No stdio, no malloc — safe to call from anywhere including near
 * (but not inside) signal handlers.
 *
 * All log lines follow the format:
 *   [YYYY-MM-DD HH:MM:SS] [LEVEL] [proc] message\n
 */

/* Log levels */
#define LOG_INFO  'I'
#define LOG_WARN  'W'
#define LOG_ERROR 'E'

/*
 * log_init()
 * Open the log file at `path` (append mode, create if missing).
 * Also mirrors output to stderr.
 * Returns 0 on success, -1 on error.
 */
int log_init(const char *path);

/*
 * log_close()
 * Close the log file descriptor.
 */
void log_close(void);

/*
 * log_msg()
 * Write one timestamped log line.
 * proc   — short process label e.g. "main", "backup", "monitor"
 * level  — LOG_INFO, LOG_WARN, LOG_ERROR
 * msg    — message string (no newline needed)
 *
 * Uses clock_gettime() + write() — no stdio.
 */
void log_msg(char level, const char *proc, const char *msg);

/*
 * log_msgf()
 * Same as log_msg but accepts a printf-style format string.
 * Formats into a stack buffer then calls write() once.
 */
void log_msgf(char level, const char *proc, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#endif /* LOGGER_H */
