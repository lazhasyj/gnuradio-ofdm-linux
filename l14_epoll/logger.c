#define _GNU_SOURCE
#include "logger.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <time.h>
#include <pthread.h>

static log_level_t g_level = LOG_INFO;
static FILE *g_fp = NULL;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

const char *log_level_name(log_level_t level) {
    switch (level) {
        case LOG_DEBUG: return "DEBUG";
        case LOG_INFO:  return "INFO";
        case LOG_WARN:  return "WARN";
        case LOG_ERROR: return "ERROR";
        default:        return "?";
    }
}

void log_init(log_level_t level, const char *file_path) {
    g_level = level;
    if (g_fp && g_fp != stderr) fclose(g_fp);
    g_fp = NULL;
    if (file_path && file_path[0]) {
        g_fp = fopen(file_path, "a");
        if (!g_fp) {
            fprintf(stderr, "[logger] cannot open %s, fallback to stderr\n", file_path);
            g_fp = stderr;
        }
    } else {
        g_fp = stderr;
    }
}

void log_write(log_level_t level, const char *fmt, ...) {
    if (level < g_level) return;
    if (!g_fp) g_fp = stderr;  /* 兜底: 未调用 log_init 时输出到 stderr, 避免 NULL 解引用 */
    char tbuf[32];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", &tm);

    pthread_mutex_lock(&g_lock);
    fprintf(g_fp, "[%s] [%s] ", tbuf, log_level_name(level));
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_fp, fmt, ap);
    va_end(ap);
    fputc('\n', g_fp);
    fflush(g_fp);
    pthread_mutex_unlock(&g_lock);
}
