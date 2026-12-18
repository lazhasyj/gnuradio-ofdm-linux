#define _GNU_SOURCE
#include "protocol.h"
#include "server.h"
#include "logger.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

typedef int (*cmd_fn)(int fd, const char *line);
typedef struct { const char *name; cmd_fn fn; } cmd_t;

static int cmd_start(int fd, const char *line) {
    (void)line;
    g_stats.running = 1;
    dprintf(fd, "OK started\n");
    return 1;
}
static int cmd_stop(int fd, const char *line) {
    (void)line;
    g_stats.running = 0;
    dprintf(fd, "OK stopped\n");
    return 1;
}
static int cmd_ping(int fd, const char *line) {
    (void)line;
    dprintf(fd, "PONG\n");
    return 1;
}
static int cmd_status(int fd, const char *line) {
    (void)line;
    pthread_mutex_lock(&g_stats.lock);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double dt = (double)(now.tv_sec - g_stats.tp_last.tv_sec)
              + (double)(now.tv_nsec - g_stats.tp_last.tv_nsec) / 1e9;
    if (dt >= 0.05) {
        g_stats.tput = (double)(g_stats.blocks - g_stats.tp_last_blocks) / dt;
        g_stats.tp_last = now;
        g_stats.tp_last_blocks = g_stats.blocks;
    }
    dprintf(fd,
        "ber=%.3e err=%ld bits=%ld pkts=%d stride=%d phase=%d "
        "tput=%.1f blocks/s workers=%d io=%s bytes=%ld blocks=%ld\n",
        g_stats.ber, g_stats.err, g_stats.bits, g_stats.npkts,
        g_stats.stride, g_stats.phase,
        g_stats.tput, g_stats.workers, g_stats.io_mode,
        g_stats.bytes, g_stats.blocks);
    pthread_mutex_unlock(&g_stats.lock);
    return 1;
}
static int cmd_set_workers(int fd, const char *line) {
    int n = atoi(line + 12);
    if (n < 1) n = 1;
    int was_running = g_stats.running;
    g_stats.running = 0;
    usleep(50000);
    if (g_tp) { tp_shutdown(g_tp); g_tp = NULL; }
    g_tp = tp_create(n);
    pthread_mutex_lock(&g_stats.lock);
    g_stats.workers = n;
    pthread_mutex_unlock(&g_stats.lock);
    if (was_running) g_stats.running = 1;
    dprintf(fd, "OK workers=%d\n", n);
    log_info("SET_WORKERS -> %d", n);
    return 1;
}
static int cmd_set_io(int fd, const char *line) {
    const char *m = line + 7;
    if (strcmp(m, "select") == 0 || strcmp(m, "poll") == 0 || strcmp(m, "epoll") == 0) {
        pthread_mutex_lock(&g_stats.lock);
        snprintf(g_stats.io_mode, sizeof(g_stats.io_mode), "%s", m);
        pthread_mutex_unlock(&g_stats.lock);
        dprintf(fd, "OK io=%s\n", m);
        log_info("SET_IO -> %s (注: 事件循环模式在下次启动生效)", m);
    } else {
        dprintf(fd, "ERR bad io (select|poll|epoll)\n");
    }
    return 1;
}
static int cmd_quit(int fd, const char *line) {
    (void)line;
    dprintf(fd, "BYE\n");
    return 0;
}
static int cmd_shutdown(int fd, const char *line) {
    (void)line;
    g_shutdown = 1;
    dprintf(fd, "OK shutting down\n");
    return 1;
}

static const cmd_t g_cmds[] = {
    {"START",       cmd_start},
    {"STOP",        cmd_stop},
    {"STATUS",      cmd_status},
    {"PING",        cmd_ping},
    {"SET_WORKERS", cmd_set_workers},
    {"SET_IO",      cmd_set_io},
    {"QUIT",        cmd_quit},
    {"SHUTDOWN",    cmd_shutdown},
};
#define NCMD (int)(sizeof(g_cmds) / sizeof(g_cmds[0]))

int protocol_handle(server_ctx_t *ctx, int fd, const char *line) {
    (void)ctx;
    for (int i = 0; i < NCMD; i++) {
        size_t nlen = strlen(g_cmds[i].name);
        if (strncmp(line, g_cmds[i].name, nlen) == 0 &&
            (line[nlen] == '\0' || line[nlen] == ' ')) {
            return g_cmds[i].fn(fd, line);
        }
    }
    dprintf(fd, "ERR unknown command\n");
    return 1;
}
