/*
 * server.c —— Level 14 epoll 高并发 OFDM 数据服务
 *
 * 在 L9 (select/poll) 基础上工程化扩展:
 *   - 事件循环支持 select / poll / epoll 三种 (--io 切换, 默认 epoll)
 *   - 配置文件 l14.conf (config 模块) + 命令行覆盖
 *   - 统一日志 (logger 模块: 时间戳/级别/可选文件)
 *   - 协议解析模块化 (protocol 模块: 命令表替代 if-else 链)
 *   - 信号优雅退出 (SIGINT/SIGTERM -> 清理资源; SIGPIPE 忽略)
 *   - 客户端断线重连 (见 client.c --reconnect)
 *
 * 构建: cmake -S . -B build && cmake --build build -j
 * 运行: ./l14_server [--conf l14.conf] [--io select|poll|epoll] [--port N] [--workers N]
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <time.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/poll.h>
#include <sys/epoll.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "server.h"
#include "protocol.h"
#include "config.h"
#include "logger.h"
#include "thread_pool.h"
#include "ber.h"

#define MAX_EVENTS 1024
#define MAX_LINE   1024
#define MAX_CONN   1024

/* ---- 全局状态 (server.h 中声明为 extern) ---- */
stats_t        g_stats;
thread_pool   *g_tp = NULL;
volatile int   g_shutdown = 0;
int            g_self_pipe[2] = {-1, -1};

static int            g_listen_fd = -1;
static int            g_epfd = -1;          /* epoll 描述符, 仅 epoll 模式有效 */
static const char    *g_data_path = NULL;
static const char    *g_tx_path   = NULL;
static uint8_t       *g_rx_buf = NULL;
static size_t         g_rx_len = 0;
static config_t       g_cfg;

/* ---- 控制连接表 ---- */
typedef struct { int fd; char buf[MAX_LINE]; int len; } ctrl_conn_t;
static ctrl_conn_t g_conns[MAX_CONN];
static int g_nconns = 0;

/* ===================== 信号 ===================== */
static void on_signal(int sig) {
    g_shutdown = 1;  /* epoll_wait/poll/select 被中断返回 EINTR, 循环检查此标志退出 */
    (void)sig;
}

/* ===================== 工具 ===================== */
void server_notify(void) {
    char c = 1;
    ssize_t wn = write(g_self_pipe[1], &c, 1);  /* < PIPE_BUF, 原子写 */
    (void)wn;
}

static void drain_pipe(void) {
    char buf[256];
    for (;;) { ssize_t n = read(g_self_pipe[0], buf, sizeof(buf)); if (n <= 0) break; }
}

static void set_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

/* ===================== 连接管理 ===================== */
static int find_conn(int fd) {
    for (int i = 0; i < g_nconns; i++) if (g_conns[i].fd == fd) return i;
    return -1;
}

static void do_accept(void) {
    for (;;) {
        int cfd = accept(g_listen_fd, NULL, NULL);
        if (cfd < 0) { if (errno == EINTR) continue; break; }
        if (g_nconns >= MAX_CONN) { log_warn("conn table full, reject fd=%d", cfd); close(cfd); break; }
        set_nonblock(cfd);
        if (g_epfd >= 0) {
            struct epoll_event e;
            e.events = EPOLLIN;          /* 水平触发: 避免 ET 漏读导致死连接 */
            e.data.fd = cfd;
            if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, cfd, &e) < 0)
                log_warn("epoll add fd=%d failed: %s", cfd, strerror(errno));
        }
        g_conns[g_nconns].fd = cfd;
        g_conns[g_nconns].len = 0;
        g_nconns++;
        log_debug("accept fd=%d (nconns=%d)", cfd, g_nconns);
    }
}

static void remove_conn(int idx) {
    if (g_epfd >= 0) epoll_ctl(g_epfd, EPOLL_CTL_DEL, g_conns[idx].fd, NULL);
    log_debug("close fd=%d", g_conns[idx].fd);
    close(g_conns[idx].fd);
    g_conns[idx] = g_conns[g_nconns - 1];
    g_nconns--;
}

/* 循环读到 EAGAIN, 处理所有完整行 (兼容 LT 和 ET). 返回 1 保持, 0 关闭 */
static int process_conn(int idx) {
    ctrl_conn_t *c = &g_conns[idx];
    for (;;) {
        ssize_t n = read(c->fd, c->buf + c->len, (sizeof(c->buf) - 1) - (size_t)c->len);
        if (n > 0) {
            c->len += (int)n;
            c->buf[c->len] = '\0';
            int start = 0;
            for (int i = 0; i < c->len; i++) {
                if (c->buf[i] == '\n') {
                    c->buf[i] = '\0';
                    if (i > start && c->buf[i - 1] == '\r') c->buf[i - 1] = '\0';
                    if (!protocol_handle(NULL, c->fd, c->buf + start)) return 0;
                    start = i + 1;
                }
            }
            if (start > 0) { memmove(c->buf, c->buf + start, (size_t)(c->len - start)); c->len -= start; }
            if (c->len >= (int)sizeof(c->buf) - 1) { log_warn("fd=%d line too long, close", c->fd); return 0; }
        } else if (n == 0) {
            return 0;  /* 对端关闭 */
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 1;  /* 本轮读完 */
            if (errno == EINTR) continue;
            return 0;
        }
    }
}

/* ===================== 事件循环: select ===================== */
static void loop_select(void) {
    log_info("event loop: select");
    while (!g_shutdown) {
        fd_set rfds; FD_ZERO(&rfds);
        FD_SET(g_listen_fd, &rfds);
        int maxfd = g_listen_fd;
        for (int i = 0; i < g_nconns; i++) { FD_SET(g_conns[i].fd, &rfds); if (g_conns[i].fd > maxfd) maxfd = g_conns[i].fd; }
        FD_SET(g_self_pipe[0], &rfds);
        if (g_self_pipe[0] > maxfd) maxfd = g_self_pipe[0];
        struct timeval tv = {0, 200000};
        int nready = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        if (nready < 0) { if (errno == EINTR) continue; break; }
        if (nready == 0) continue;
        if (FD_ISSET(g_listen_fd, &rfds)) do_accept();
        for (int i = 0; i < g_nconns; ) {
            if (FD_ISSET(g_conns[i].fd, &rfds)) { if (!process_conn(i)) { remove_conn(i); continue; } }
            i++;
        }
        if (FD_ISSET(g_self_pipe[0], &rfds)) drain_pipe();
    }
}

/* ===================== 事件循环: poll ===================== */
static void loop_poll(void) {
    log_info("event loop: poll");
    while (!g_shutdown) {
        struct pollfd pfds[MAX_CONN + 3];
        int nf = 0;
        pfds[nf].fd = g_listen_fd; pfds[nf].events = POLLIN; nf++;
        for (int i = 0; i < g_nconns; i++) { pfds[nf].fd = g_conns[i].fd; pfds[nf].events = POLLIN; nf++; }
        pfds[nf].fd = g_self_pipe[0]; pfds[nf].events = POLLIN; nf++;
        int nready = poll(pfds, (nfds_t)nf, 200);
        if (nready < 0) { if (errno == EINTR) continue; break; }
        if (nready == 0) continue;
        int n = g_nconns;  /* 快照, 见 L9 注释: do_accept 会追加使 g_nconns 变大 */
        if (pfds[0].revents & POLLIN) do_accept();
        int pi = 1;
        int to_close[MAX_CONN], ncls = 0;
        for (int i = 0; i < n; i++, pi++) {
            if (pfds[pi].revents & (POLLIN | POLLERR | POLLHUP))
                if (!process_conn(i)) to_close[ncls++] = i;
        }
        for (int k = ncls - 1; k >= 0; k--) remove_conn(to_close[k]);
        if (pfds[nf - 1].revents & POLLIN) drain_pipe();
    }
}

/* ===================== 事件循环: epoll ===================== */
static void loop_epoll(void) {
    g_epfd = epoll_create1(EPOLL_CLOEXEC);
    if (g_epfd < 0) { log_error("epoll_create1: %s", strerror(errno)); return; }
    struct epoll_event ev;
    ev.events = EPOLLIN; ev.data.fd = g_listen_fd;
    if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, g_listen_fd, &ev) < 0) log_error("epoll add listen: %s", strerror(errno));
    ev.events = EPOLLIN; ev.data.fd = g_self_pipe[0];
    if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, g_self_pipe[0], &ev) < 0) log_error("epoll add pipe: %s", strerror(errno));

    struct epoll_event events[MAX_EVENTS];
    log_info("event loop: epoll (level-triggered)");
    while (!g_shutdown) {
        int nfds = epoll_wait(g_epfd, events, MAX_EVENTS, 200);
        if (nfds < 0) { if (errno == EINTR) continue; log_error("epoll_wait: %s", strerror(errno)); break; }
        for (int i = 0; i < nfds; i++) {
            int fd = events[i].data.fd;
            if (fd == g_listen_fd) {
                do_accept();
            } else if (fd == g_self_pipe[0]) {
                drain_pipe();
            } else {
                int idx = find_conn(fd);
                if (idx >= 0) { if (!process_conn(idx)) remove_conn(idx); }
            }
        }
    }
    close(g_epfd);
    g_epfd = -1;
}

/* ===================== 数据源线程 + worker 任务 ===================== */
static void ber_task(void *arg) {
    (void)arg;
    ber_result_t res;
    if (compute_ber(g_tx_path, g_rx_buf, g_rx_len, &res) == 0) {
        pthread_mutex_lock(&g_stats.lock);
        g_stats.blocks++;
        g_stats.bytes += (long)g_rx_len;
        g_stats.bits  += res.bits;
        g_stats.err   += res.err;
        g_stats.npkts  = res.npkts;
        g_stats.stride = res.stride;
        g_stats.phase  = res.phase;
        if (g_stats.bits > 0) g_stats.ber = (double)g_stats.err / (double)g_stats.bits;
        pthread_mutex_unlock(&g_stats.lock);
    }
    server_notify();  /* 唤醒事件循环 (让 STATUS 能拿到最新统计) */
}

static void *data_thread(void *arg) {
    (void)arg;
    while (!g_shutdown) {
        if (!g_stats.running) { usleep(10000); continue; }
        /* 反压: 队列待处理 > workers*4 时让 worker 消化 */
        while (g_tp && tp_pending(g_tp) > g_stats.workers * 4 && !g_shutdown && g_stats.running)
            usleep(2000);
        if (g_shutdown || !g_stats.running) continue;
        if (g_tp) tp_submit(g_tp, ber_task, NULL);
    }
    return NULL;
}

/* ===================== 启动预热 ===================== */
static void warmup(void) {
    FILE *f = fopen(g_data_path, "rb");
    if (!f) { log_error("open data %s: %s", g_data_path, strerror(errno)); exit(1); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { log_error("empty data file"); exit(1); }
    g_rx_len = (size_t)sz;
    g_rx_buf = malloc(g_rx_len);
    if (!g_rx_buf) { log_error("malloc rx"); exit(1); }
    if (fread(g_rx_buf, 1, g_rx_len, f) != g_rx_len) { log_error("read data"); exit(1); }
    fclose(f);

    ber_result_t res;
    if (compute_ber(g_tx_path, g_rx_buf, g_rx_len, &res) != 0) { log_error("warmup compute_ber failed"); exit(1); }
    pthread_mutex_lock(&g_stats.lock);
    g_stats.blocks = 1; g_stats.bytes = (long)g_rx_len;
    g_stats.bits = res.bits; g_stats.err = res.err; g_stats.ber = res.ber;
    g_stats.npkts = res.npkts; g_stats.stride = res.stride; g_stats.phase = res.phase;
    clock_gettime(CLOCK_MONOTONIC, &g_stats.tp_last);
    g_stats.tp_last_blocks = 1;
    pthread_mutex_unlock(&g_stats.lock);
    log_info("warmup done: ber=%.3e err=%ld bits=%ld pkts=%d", res.ber, res.err, res.bits, res.npkts);
}

/* ===================== main ===================== */
int main(int argc, char **argv) {
    config_defaults(&g_cfg);

    /* 第一遍: 找 --conf */
    const char *conf_path = "l14.conf";
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--conf") == 0 && i + 1 < argc) conf_path = argv[++i];
    int conf_loaded = (config_load(&g_cfg, conf_path) == 0);

    /* 第二遍: 命令行覆盖配置文件 */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--conf") == 0) { i++; continue; }
        else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc)      g_cfg.port = atoi(argv[++i]);
        else if (strcmp(argv[i], "--io") == 0 && i + 1 < argc)        { strncpy(g_cfg.io, argv[++i], sizeof(g_cfg.io)-1); g_cfg.io[sizeof(g_cfg.io)-1]='\0'; }
        else if (strcmp(argv[i], "--workers") == 0 && i + 1 < argc)   g_cfg.workers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--data") == 0 && i + 1 < argc)      { strncpy(g_cfg.data, argv[++i], sizeof(g_cfg.data)-1); g_cfg.data[sizeof(g_cfg.data)-1]='\0'; }
        else if (strcmp(argv[i], "--tx") == 0 && i + 1 < argc)        { strncpy(g_cfg.tx, argv[++i], sizeof(g_cfg.tx)-1); g_cfg.tx[sizeof(g_cfg.tx)-1]='\0'; }
        else if (strcmp(argv[i], "--log-level") == 0 && i + 1 < argc) g_cfg.log_level = atoi(argv[++i]);
        else if (strcmp(argv[i], "--log-file") == 0 && i + 1 < argc)  { strncpy(g_cfg.log_file, argv[++i], sizeof(g_cfg.log_file)-1); g_cfg.log_file[sizeof(g_cfg.log_file)-1]='\0'; }
        else { fprintf(stderr, "unknown arg: %s\n", argv[i]); return 1; }
    }
    if (g_cfg.workers < 1) g_cfg.workers = 1;
    if (strcmp(g_cfg.io, "select") != 0 && strcmp(g_cfg.io, "poll") != 0 && strcmp(g_cfg.io, "epoll") != 0) {
        fprintf(stderr, "bad --io (select|poll|epoll)\n"); return 1;
    }

    g_data_path = g_cfg.data;
    g_tx_path   = g_cfg.tx;

    log_init((log_level_t)g_cfg.log_level, g_cfg.log_file);
    if (conf_loaded) log_info("loaded config: %s", conf_path);
    else log_info("config %s not found, using defaults + cli", conf_path);

    /* 信号: SIGINT/SIGTERM 优雅退出, SIGPIPE 忽略 (写已关闭 socket 不崩) */
    struct sigaction sa; memset(&sa, 0, sizeof(sa)); sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    pthread_mutex_init(&g_stats.lock, NULL);
    g_stats.workers = g_cfg.workers;
    snprintf(g_stats.io_mode, sizeof(g_stats.io_mode), "%s", g_cfg.io);
    g_stats.running = 0;

    if (pipe(g_self_pipe) < 0) { log_error("pipe: %s", strerror(errno)); return 1; }
    fcntl(g_self_pipe[0], F_SETFL, O_NONBLOCK);

    warmup();
    g_tp = tp_create(g_cfg.workers);

    g_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen_fd < 0) { log_error("socket: %s", strerror(errno)); return 1; }
    set_nonblock(g_listen_fd);
    int opt = 1;
    setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in saddr; memset(&saddr, 0, sizeof(saddr));
    saddr.sin_family = AF_INET; saddr.sin_addr.s_addr = htonl(INADDR_ANY); saddr.sin_port = htons((uint16_t)g_cfg.port);
    if (bind(g_listen_fd, (struct sockaddr *)&saddr, sizeof(saddr)) < 0) { log_error("bind port %d: %s", g_cfg.port, strerror(errno)); return 1; }
    if (listen(g_listen_fd, 128) < 0) { log_error("listen: %s", strerror(errno)); return 1; }

    pthread_t dt;
    pthread_create(&dt, NULL, data_thread, NULL);

    log_info("l14_server up: port=%d io=%s workers=%d data=%s tx=%s | baseline ber=%.3e",
             g_cfg.port, g_cfg.io, g_cfg.workers, g_data_path, g_tx_path, g_stats.ber);

    if (strcmp(g_cfg.io, "epoll") == 0)      loop_epoll();
    else if (strcmp(g_cfg.io, "poll") == 0)  loop_poll();
    else                                     loop_select();

    /* ---- 优雅退出清理 ---- */
    log_info("shutting down...");
    g_shutdown = 1;
    g_stats.running = 0;
    pthread_join(dt, NULL);
    if (g_tp) { tp_shutdown(g_tp); g_tp = NULL; }
    close(g_listen_fd);
    close(g_self_pipe[0]); close(g_self_pipe[1]);
    for (int i = 0; i < g_nconns; i++) close(g_conns[i].fd);
    free(g_rx_buf);
    pthread_mutex_destroy(&g_stats.lock);
    log_info("clean exit, total blocks=%ld ber=%.3e", g_stats.blocks, g_stats.ber);
    return 0;
}
