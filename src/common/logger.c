// ==================================================
// Reusable Diagnostic & Error Logger Implementation
// ==================================================

#include "common/logger.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/**
 * @brief Converts a LogLevel enum value into its uppercase string representation.
 *
 * @param level Severity level to convert.
 * @return const char* Static label ("INFO", "WARN", "ERROR", or "LOG" fallback).
 */
static const char *level_to_str(LogLevel level)
{
    switch (level)
    {
    case LOG_LEVEL_INFO:
        return "INFO";
    case LOG_LEVEL_WARN:
        return "WARN";
    case LOG_LEVEL_ERROR:
        return "ERROR";
    default:
        return "LOG";
    }
}

/**
 * @brief Formats and writes a diagnostic message to stderr using a va_list.
 *
 * Prepends component and severity tags, formats the caller message, optionally
 * appends the strerror() text for @p err_num, and flushes stderr immediately.
 *
 * @param level         Severity level for the log entry.
 * @param component     Origin module or node label; defaults to "App" if NULL or empty.
 * @param include_errno Non-zero to append strerror(err_num), zero to omit it.
 * @param err_num       Saved errno value used when @p include_errno is non-zero.
 * @param fmt           printf-style format string for the log message.
 * @param args          Initialized argument list corresponding to @p fmt.
 */
static void vlog_base(LogLevel level, const char *component, int include_errno, int err_num,
                      const char *fmt, va_list args)
{
    const char *comp = (component && *component) ? component : "App";
    const char *lvl = level_to_str(level);

    fprintf(stderr, "[%s][%s] ", comp, lvl);
    vfprintf(stderr, fmt, args);

    if (include_errno)
    {
        fprintf(stderr, ": %s", strerror(err_num));
    }

    fprintf(stderr, "\n");
    fflush(stderr);
}

void log_msg(LogLevel level, const char *component, const char *fmt, ...)
{
    int saved_errno = errno;
    va_list args;
    va_start(args, fmt);
    vlog_base(level, component, 0, saved_errno, fmt, args);
    va_end(args);
    errno = saved_errno;
}

void log_errno(LogLevel level, const char *component, const char *fmt, ...)
{
    int saved_errno = errno;
    va_list args;
    va_start(args, fmt);
    vlog_base(level, component, 1, saved_errno, fmt, args);
    va_end(args);
    errno = saved_errno;
}
