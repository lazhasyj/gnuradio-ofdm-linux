/*
 * ctrl_server.c —— Level 9 多线程 OFDM 数据处理控制服务器
 *
 * 主线程: select()/poll() 事件循环 (--io 切换), 监听 TCP 控制端口 + self-pipe
 * 工作线程池: 并发调 compute_ber 算 BER
 * 数据源线程: 循环读 --data 文件, 每块投递线程池
 * 控制命令: START / STOP / STATUS / SET_WORKERS N / SET_IO select|poll / QUIT / SHUTDOWN
 *
 * 编译: gcc -O2 -Wall -o ctrl_server ctrl_server.c thread_pool.c ber.c -lpthread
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
#include <netinet/in.h>
#include <arpa/inet.h>

#include "thread_pool.h"
#include "ber.h"

#define DEFAULT_PORT     9000
#define DEFAULT_WORKERS  4
#define DEFAULT_IO       "select"
#define DEFAULT_DATA     "../data/ber_rx_l8.dat"
#define DEFAULT_TX       "../data/ber_tx_l8.dat"
#define MAX_CTRL         256
#define MAX_LINE         1024

/* ---- 共享统计 (互斥锁保护) ---- */
typedef struct {
    pthread_mutex_t lock;
    int    running;        /* 数据流是否在跑                       */
    int    workers;
    char   io_mode[8];     /* "select" / "poll"                    */
    long   blocks;         /* 已处理块数 (含预热首块)              */
    long   bytes;          /* 已处理字节数                         */
    long   bits;           /* 累计比特数                           */
    long   err;            /* 累计误比特数                         */
    double ber;            /* err/bits                             */
    int    npkts;
    int    stride, phase;
    double tput;           /* 最近一次 STATUS 计算的块/秒          */
    struct timespec tp_last;
    long   tp_last_blocks;
} stats_t;

static stats_t        g_stats;
static thread_pool   *g_tp = NULL;
static int            g_self_pipe[2] = {-1, -1};
static int            g_listen_fd = -1;
static const char    *g_data_path = DEFAULT_DATA;
static const char    *g_tx_path   = DEFAULT_TX;
static volatile int   g_shutdown = 0;

static uint8_t       *g_rx_buf = NULL;   /* 数据源文件预读到内存, worker 只读共享 */
static size_t         g_rx_len = 0;

/* ---- 控制连接表 ---- */
typedef struct {
    int  fd;
    char buf[MAX_LINE];
    int  len;
} ctrl_conn_t;
static ctrl_conn_t g_conns[MAX_CTRL];
static int         g_nconns = 0;

/* ===================== 工具函数 ===================== */

static void drain_pipe(void) {
    char buf[256];
    for (;;) {
        ssize_t n = read(g_self_pipe[0], buf, sizeof(buf));
        if (n <= 0) break;
    }
}

static void do_accept(void) {
    for (;;) {
        int cfd = accept(g_listen_fd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (g_nconns >= MAX_CTRL) { close(cfd); break; }
        g_conns[g_nconns].fd = cfd;
        g_conns[g_nconns].len = 0;
        g_nconns++;
    }
}

static void remove_conn(int idx) {
    close(g_conns[idx].fd);
    g_conns[idx] = g_conns[g_nconns - 1];
    g_nconns--;
}

/* 返回 1 保持连接, 0 关闭连接 (QUIT) */
static int handle_cmd(int fd, const char *line) {
    char resp[MAX_LINE * 2];
    int close_conn = 0;

    if (strcmp(line, "START") == 0) {
        g_stats.running = 1;
        snprintf(resp, sizeof(resp), "OK started\n");
    } else if (strcmp(line, "STOP") == 0) {
        g_stats.running = 0;
        snprintf(resp, sizeof(resp), "OK stopped\n");
    } else if (strcmp(line, "STATUS") == 0) {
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
        snprintf(resp, sizeof(resp),
            "ber=%.3e err=%ld bits=%ld pkts=%d stride=%d phase=%d "
            "tput=%.1f blocks/s workers=%d io=%s bytes=%ld blocks=%ld\n",
            g_stats.ber, g_stats.err, g_stats.bits, g_stats.npkts,
            g_stats.stride, g_stats.phase,
            g_stats.tput, g_stats.workers, g_stats.io_mode,
            g_stats.bytes, g_stats.blocks);
        pthread_mutex_unlock(&g_stats.lock);
    } else if (strncmp(line, "SET_WORKERS ", 12) == 0) {
        int n = atoi(line + 12);
        if (n < 1) n = 1;
        int was_running = g_stats.running;
        g_stats.running = 0;
        usleep(50000);  /* 等数据线程退出投递 */
        if (g_tp) { tp_shutdown(g_tp); g_tp = NULL; }
        g_tp = tp_create(n);
        pthread_mutex_lock(&g_stats.lock);
        g_stats.workers = n;
        pthread_mutex_unlock(&g_stats.lock);
        if (was_running) g_stats.running = 1;
        snprintf(resp, sizeof(resp), "OK workers=%d\n", n);
    } else if (strncmp(line, "SET_IO ", 7) == 0) {
        const char *m = line + 7;
        if (strcmp(m, "select") == 0 || strcmp(m, "poll") == 0) {
            pthread_mutex_lock(&g_stats.lock);
            memset(g_stats.io_mode, 0, sizeof(g_stats.io_mode));
            strncpy(g_stats.io_mode, m, sizeof(g_stats.io_mode) - 1);
            pthread_mutex_unlock(&g_stats.lock);
            snprintf(resp, sizeof(resp), "OK io=%s\n", m);
        } else {
            snprintf(resp, sizeof(resp), "ERR bad io (select|poll)\n");
        }
    } else if (strcmp(line, "QUIT") == 0) {
        snprintf(resp, sizeof(resp), "BYE\n");
        close_conn = 1;
    } else if (strcmp(line, "SHUTDOWN") == 0) {
        g_shutdown = 1;
        snprintf(resp, sizeof(resp), "OK shutting down\n");
    } else {
        snprintf(resp, sizeof(resp), "ERR unknown command\n");
    }
    ssize_t wn = write(fd, resp, strlen(resp));
    (void)wn;
    return close_conn ? 0 : 1;
}

static int process_conn(int idx) {
    ctrl_conn_t *c = &g_conns[idx];
    ssize_t n = read(c->fd, c->buf + c->len, (sizeof(c->buf) - 1) - (size_t)c->len);
    if (n <= 0) return 0;
    c->len += (int)n;
    c->buf[c->len] = '\0';

    int start = 0;
    for (int i = 0; i < c->len; i++) {
        if (c->buf[i] == '\n') {
            c->buf[i] = '\0';
            if (i > start && c->buf[i - 1] == '\r') c->buf[i - 1] = '\0';
            if (!handle_cmd(c->fd, c->buf + start)) return 0;
            start = i + 1;
        }
    }
    if (start > 0) {
        memmove(c->buf, c->buf + start, (size_t)(c->len - start));
        c->len -= start;
    }
    return 1;
}

/* ===================== 事件循环 ===================== */

static void event_loop(void) {
    while (!g_shutdown) {
        int use_poll = (strcmp(g_stats.io_mode, "poll") == 0);
        int nready;

        if (use_poll) {
            struct pollfd pfds[MAX_CTRL + 3];
            int nf = 0;
            pfds[nf].fd = g_listen_fd; pfds[nf].events = POLLIN; nf++;
            for (int i = 0; i < g_nconns; i++) {
                pfds[nf].fd = g_conns[i].fd; pfds[nf].events = POLLIN; nf++;
            }
            pfds[nf].fd = g_self_pipe[0]; pfds[nf].events = POLLIN; nf++;

            nready = poll(pfds, (nfds_t)nf, 200);
            if (nready < 0) { if (errno == EINTR) continue; break; }
            if (nready == 0) continue;

            int n = g_nconns;  /* 快照: do_accept 会追加新连接使 g_nconns 变大,
                                  但 pfds[] 是 accept 之前构建的, 不含它们.
                                  本轮只处理快照 [0,n) 内的连接, 否则 pi 越过 pfds[]
                                  读到未初始化 revents → 误判 POLLIN → 对尚无数据的
                                  新连接阻塞 read → 事件循环挂死 (poll 高并发崩溃根因) */
            if (pfds[0].revents & POLLIN) do_accept();
            int pi = 1;
            int to_close[MAX_CTRL], ncls = 0;
            for (int i = 0; i < n; i++, pi++) {
                if (pfds[pi].revents & (POLLIN | POLLERR | POLLHUP)) {
                    if (!process_conn(i))
                        to_close[ncls++] = i;
                }
            }
            /* 从后往前删除: remove_conn 会把末尾元素移到被删位置,
               若在遍历中删会导致 pfds[] 与 g_conns[] 错位, 后续连接漏服务 */
            for (int k = ncls - 1; k >= 0; k--) remove_conn(to_close[k]);
            if (pfds[nf - 1].revents & POLLIN) drain_pipe();
        } else {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(g_listen_fd, &rfds);
            int maxfd = g_listen_fd;
            for (int i = 0; i < g_nconns; i++) {
                FD_SET(g_conns[i].fd, &rfds);
                if (g_conns[i].fd > maxfd) maxfd = g_conns[i].fd;
            }
            FD_SET(g_self_pipe[0], &rfds);
            if (g_self_pipe[0] > maxfd) maxfd = g_self_pipe[0];

            struct timeval tv = {0, 200000};
            nready = select(maxfd + 1, &rfds, NULL, NULL, &tv);
            if (nready < 0) { if (errno == EINTR) continue; break; }
            if (nready == 0) continue;

            if (FD_ISSET(g_listen_fd, &rfds)) do_accept();
            for (int i = 0; i < g_nconns; ) {
                if (FD_ISSET(g_conns[i].fd, &rfds)) {
                    if (!process_conn(i)) { remove_conn(i); continue; }
                }
                i++;
            }
            if (FD_ISSET(g_self_pipe[0], &rfds)) drain_pipe();
        }
    }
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
        if (g_stats.bits > 0)
            g_stats.ber = (double)g_stats.err / (double)g_stats.bits;
        pthread_mutex_unlock(&g_stats.lock);
    }
    char c = 1;
    ssize_t wn = write(g_self_pipe[1], &c, 1);  /* 1 字节 < PIPE_BUF, 原子 */
    (void)wn;
}

static void *data_thread(void *arg) {
    (void)arg;
    while (!g_shutdown) {
        if (!g_stats.running) { usleep(10000); continue; }
        /* 反压: 队列待处理 > workers*4 时让 worker 消化, 避免爆队列 */
        while (g_tp && tp_pending(g_tp) > g_stats.workers * 4
               && !g_shutdown && g_stats.running) {
            usleep(2000);
        }
        if (g_shutdown || !g_stats.running) continue;
        if (g_tp) tp_submit(g_tp, ber_task, NULL);
    }
    return NULL;
}

/* ===================== 启动预热 ===================== */

static void warmup(void) {
    FILE *f = fopen(g_data_path, "rb");
    if (!f) { perror("open data"); exit(1); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fprintf(stderr, "empty data file\n"); exit(1); }
    g_rx_len = (size_t)sz;
    g_rx_buf = malloc(g_rx_len);
    if (!g_rx_buf) { fprintf(stderr, "malloc rx\n"); exit(1); }
    if (fread(g_rx_buf, 1, g_rx_len, f) != g_rx_len) { fprintf(stderr, "read data\n"); exit(1); }
    fclose(f);

    /* 单线程预热一次 compute_ber: 初始化 ber.c 的 popcount 表, 消除多线程首次竞态 */
    ber_result_t res;
    if (compute_ber(g_tx_path, g_rx_buf, g_rx_len, &res) != 0) {
        fprintf(stderr, "warmup compute_ber failed\n");
        exit(1);
    }
    /* 预热结果作为首块记入统计, STATUS 立即可返回基线 BER */
    pthread_mutex_lock(&g_stats.lock);
    g_stats.blocks = 1;
    g_stats.bytes  = (long)g_rx_len;
    g_stats.bits   = res.bits;
    g_stats.err    = res.err;
    g_stats.ber    = res.ber;
    g_stats.npkts  = res.npkts;
    g_stats.stride = res.stride;
    g_stats.phase  = res.phase;
    clock_gettime(CLOCK_MONOTONIC, &g_stats.tp_last);
    g_stats.tp_last_blocks = 1;
    pthread_mutex_unlock(&g_stats.lock);
}

/* ===================== main ===================== */

int main(int argc, char **argv) {
    int port = DEFAULT_PORT;
    int workers = DEFAULT_WORKERS;
    const char *io = DEFAULT_IO;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc)          port = atoi(argv[++i]);
        else if (strcmp(argv[i], "--io") == 0 && i + 1 < argc)        io = argv[++i];
        else if (strcmp(argv[i], "--workers") == 0 && i + 1 < argc)   workers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--data") == 0 && i + 1 < argc)      g_data_path = argv[++i];
        else if (strcmp(argv[i], "--tx") == 0 && i + 1 < argc)        g_tx_path = argv[++i];
        else { fprintf(stderr, "unknown arg: %s\n", argv[i]); return 1; }
    }
    if (workers < 1) workers = 1;
    if (strcmp(io, "select") != 0 && strcmp(io, "poll") != 0) {
        fprintf(stderr, "bad --io (select|poll)\n"); return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    pthread_mutex_init(&g_stats.lock, NULL);
    g_stats.workers = workers;
    memset(g_stats.io_mode, 0, sizeof(g_stats.io_mode));
    strncpy(g_stats.io_mode, io, sizeof(g_stats.io_mode) - 1);
    g_stats.running = 0;

    if (pipe(g_self_pipe) < 0) { perror("pipe"); return 1; }
    fcntl(g_self_pipe[0], F_SETFL, O_NONBLOCK);

    warmup();

    g_tp = tp_create(workers);

    g_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen_fd < 0) { perror("socket"); return 1; }
    fcntl(g_listen_fd, F_SETFL, O_NONBLOCK);  /* do_accept 循环 accept 到 EAGAIN, 不能阻塞 */
    int opt = 1;
    setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons((uint16_t)port);
    if (bind(g_listen_fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("bind"); return 1; }
    if (listen(g_listen_fd, 128) < 0) { perror("listen"); return 1; }

    pthread_t dt;
    pthread_create(&dt, NULL, data_thread, NULL);

    fprintf(stderr,
        "[ctrl_server] port=%d io=%s workers=%d data=%s tx=%s | "
        "baseline: ber=%.3e err=%ld bits=%ld pkts=%d (warmed up)\n",
        port, io, workers, g_data_path, g_tx_path,
        g_stats.ber, g_stats.err, g_stats.bits, g_stats.npkts);

    event_loop();

    g_shutdown = 1;
    g_stats.running = 0;
    pthread_join(dt, NULL);
    if (g_tp) { tp_shutdown(g_tp); g_tp = NULL; }
    close(g_listen_fd);
    close(g_self_pipe[0]);
    close(g_self_pipe[1]);
    for (int i = 0; i < g_nconns; i++) close(g_conns[i].fd);
    free(g_rx_buf);
    pthread_mutex_destroy(&g_stats.lock);
    return 0;
}
