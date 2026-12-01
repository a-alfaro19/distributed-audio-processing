// ==========================================
// Reusable Diagnostic & Error Logger Header
// ==========================================

#ifndef LOGGER_H
#define LOGGER_H

typedef enum
{
    LOG_LEVEL_INFO = 0,
    LOG_LEVEL_WARN,
    LOG_LEVEL_ERROR
} LogLevel;

/**
 * @brief Logs a formatted diagnostic message tagged with severity and component.
 *
 * @param level     Severity level (LOG_LEVEL_INFO, LOG_LEVEL_WARN, LOG_LEVEL_ERROR).
 * @param component Origin module or node name (e.g., "Master", "Worker 1", "Socket").
 * @param fmt       printf-style format string.
 * @param ...       Format arguments.
 */
void log_msg(LogLevel level, const char *component, const char *fmt, ...);

/**
 * @brief Logs a formatted message appending the current errno description.
 *
 * Preserves errno across formatting calls so callers can inspect it safely.
 *
 * @param level     Severity level (typically LOG_LEVEL_WARN or LOG_LEVEL_ERROR).
 * @param component Origin module or node name.
 * @param fmt       printf-style format string.
 * @param ...       Format arguments.
 */
void log_errno(LogLevel level, const char *component, const char *fmt, ...);

#endif /* LOGGER_H */
