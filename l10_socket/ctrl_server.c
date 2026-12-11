/*
 * ctrl_server.c —— Level 10 双协议 OFDM 控制服务器 (TCP + UDP)
 *
 * 主线程: poll() 事件循环, 监听 TCP 控制端口 + self-pipe (TCP 走行协议)
 * UDP 线程: 阻塞 recv, 用 MSG_PEEK 判型:
 *   - 含 rudp 魔数 (pkt[4]==0, 长度>=9) → 走 rudp 可靠路径 (回 ACK)
 *   - 可打印 ASCII 文本 → 裸 UDP 命令路径 (响应原样发回, 无可靠性, 供 bench 对比)
 *   - 其他 (stray ACK / 坏包) → 丢弃
 * 工作线程池: 并发调 compute_ber
 * 数据源线程: 循环读 --data 文件, 每块投递线程池
 * 命令: START / STOP / STATUS / SET_WORKERS N / QUIT / SHUTDOWN  (TCP/UDP 通用)
 *
 * 编译: gcc -O2 -Wall -o ctrl_server ctrl_server.c thread_pool.c ber.c rudp.c sock.c -lpthread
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
#include <sys/poll.h>

#include "thread_pool.h"
#include "ber.h"
#include "sock.h"
#include "rudp.h"

#define DEFAULT_PORT     16101
#define DEFAULT_WORKERS  4
#define DEFAULT_DATA     "../data/ber_rx_l8.dat"
#define DEFAULT_TX       "../data/ber_tx_l8.dat"
#define MAX_CTRL         256
#define MAX_LINE         1024
#define MAX_RESP         2048

/* ---- 共享统计 (互斥锁保护) ---- */
typedef struct {
    pthread_mutex_t lock;
    int    running;
    int    workers;
    long   blocks, bytes, bits, err;
    double ber;
    int    npkts, stride, phase;
    double tput;
    struct timespec tp_last;
    long   tp_last_blocks;
} stats_t;

static stats_t        g_stats;
static thread_pool   *g_tp = NULL;
static int            g_self_pipe[2] = {-1, -1};
static int            g_listen_fd = -1;   /* TCP */
static int            g_udp_fd = -1;
static rudp_t         g_rudp;
static const char    *g_data_path = DEFAULT_DATA;
static const char    *g_tx_path   = DEFAULT_TX;
static volatile int   g_shutdown = 0;
static uint8_t       *g_rx_buf = NULL;
static size_t         g_rx_len = 0;

/* TCP 连接表 (行协议) */
static line_conn_t g_conns[MAX_CTRL];
static int         g_nconns = 0;

/* ===================== handle_cmd: 通用命令逻辑, 响应填入 resp ===================== */
/* 返回 1=继续, 0=QUIT(TCP 关连接; UDP 无连接忽略) */
static int handle_cmd(const char *line, char *resp, int respsz) {
    int close_conn = 0;
    if (strcmp(line, "START") == 0) {
        g_stats.running = 1;
        snprintf(resp, respsz, "OK started");
    } else if (strcmp(line, "STOP") == 0) {
        g_stats.running = 0;
        snprintf(resp, respsz, "OK stopped");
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
        snprintf(resp, respsz,
            "ber=%.3e err=%ld bits=%ld pkts=%d stride=%d phase=%d "
            "tput=%.1f blocks/s workers=%d bytes=%ld blocks=%ld",
            g_stats.ber, g_stats.err, g_stats.bits, g_stats.npkts,
            g_stats.stride, g_stats.phase,
            g_stats.tput, g_stats.workers, g_stats.bytes, g_stats.blocks);
        pthread_mutex_unlock(&g_stats.lock);
    } else if (strncmp(line, "SET_WORKERS ", 12) == 0) {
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
        snprintf(resp, respsz, "OK workers=%d", n);
    } else if (strcmp(line, "QUIT") == 0) {
        snprintf(resp, respsz, "BYE");
        close_conn = 1;
    } else if (strcmp(line, "SHUTDOWN") == 0) {
        g_shutdown = 1;
        snprintf(resp, respsz, "OK shutting down");
    } else {
        snprintf(resp, respsz, "ERR unknown command");
    }
    return close_conn ? 0 : 1;
}

/* ===================== TCP 连接管理 ===================== */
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
        if (cfd < 0) { if (errno == EINTR) continue; break; }
        if (g_nconns >= MAX_CTRL) { close(cfd); break; }
        line_conn_init(&g_conns[g_nconns], cfd);
        g_nconns++;
    }
}

static void remove_conn(int idx) {
    close(g_conns[idx].fd);
    g_conns[idx] = g_conns[g_nconns - 1];
    g_nconns--;
}

static int process_conn(int idx) {
    char line[MAX_LINE], resp[MAX_RESP];
    if (line_conn_readline(&g_conns[idx], line, sizeof(line)) != 1) return 0;
    int keep = handle_cmd(line, resp, sizeof(resp));
    line_conn_writeline(g_conns[idx].fd, resp);
    return keep;
}

/* ===================== 主事件循环 (TCP + self-pipe) ===================== */
static void event_loop(void) {
    while (!g_shutdown) {
        struct pollfd pfds[MAX_CTRL + 2];
        int nf = 0;
        pfds[nf].fd = g_listen_fd; pfds[nf].events = POLLIN; nf++;
        for (int i = 0; i < g_nconns; i++) {
            pfds[nf].fd = g_conns[i].fd; pfds[nf].events = POLLIN; nf++;
        }
        pfds[nf].fd = g_self_pipe[0]; pfds[nf].events = POLLIN; nf++;

        int nready = poll(pfds, (nfds_t)nf, 200);
        if (nready < 0) { if (errno == EINTR) continue; break; }
        if (nready == 0) continue;

        int n = g_nconns;  /* 快照, 同 L9 poll 修复 */
        if (pfds[0].revents & POLLIN) do_accept();
        int pi = 1;
        int to_close[MAX_CTRL], ncls = 0;
        for (int i = 0; i < n; i++, pi++) {
            if (pfds[pi].revents & (POLLIN | POLLERR | POLLHUP))
                if (!process_conn(i)) to_close[ncls++] = i;
        }
        for (int k = ncls - 1; k >= 0; k--) remove_conn(to_close[k]);
        if (pfds[nf - 1].revents & POLLIN) drain_pipe();
    }
}

/* ===================== UDP 线程 (rudp 可靠 + 裸 UDP 双模式) ===================== */
/* 判型依据:
 *   rudp DATA 帧 = [seq:4][type=0:1][dlen:2][payload][crc:2], 第 5 字节 pkt[4]==0, 长>=9
 *   裸 UDP 文本命令 = 全可打印 ASCII, 第 5 字节 != 0
 *   用 MSG_PEEK 先看不取, 判型后由对应路径真正 recvfrom 取走 (单读线程, 无竞争). */
static int looks_like_rudp(const uint8_t *pkt, int n) {
    return n >= 9 && pkt[4] == 0;   /* TYPE_DATA */
}
static int is_text_cmd(const uint8_t *pkt, int n) {
    if (n <= 0 || n >= MAX_LINE) return 0;
    for (int i = 0; i < n; i++) {
        uint8_t c = pkt[i];
        if (!(c == '\t' || c == '\n' || c == '\r' || (c >= 0x20 && c <= 0x7e)))
            return 0;
    }
    return 1;
}

static void *udp_thread(void *arg) {
    (void)arg;
    char line[MAX_LINE], resp[MAX_RESP];
    uint8_t peek[2048];
    while (!g_shutdown) {
        struct sockaddr_in sa;
        socklen_t sl = sizeof(sa);
        int n = recvfrom(g_udp_fd, peek, sizeof(peek), MSG_PEEK,
                         (struct sockaddr *)&sa, &sl);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue; /* 超时→查 g_shutdown 退出 */
            if (errno == EINTR) continue;
            continue;
        }
        if (looks_like_rudp(peek, n)) {
            /* 可靠 UDP: rudp_recv 真正取走该帧, 内部回 ACK + 去重 */
            int m = rudp_recv(&g_rudp, line, sizeof(line));
            if (m <= 0) continue;
            line[m] = '\0';
            handle_cmd(line, resp, sizeof(resp));
            rudp_send(&g_rudp, resp, (int)strlen(resp));
            if (strcmp(line, "SHUTDOWN") == 0) break;
        } else if (is_text_cmd(peek, n)) {
            /* 裸 UDP: 真正取走, 当纯文本命令处理, 响应原样发回 (无可靠性, 供 bench 对比) */
            struct sockaddr_in sa2;
            socklen_t sl2 = sizeof(sa2);
            int m = recvfrom(g_udp_fd, peek, sizeof(peek), 0,
                             (struct sockaddr *)&sa2, &sl2);
            if (m <= 0) continue;
            if (m >= MAX_LINE) m = MAX_LINE - 1;
            memcpy(line, peek, (size_t)m);
            line[m] = '\0';
            while (m > 0 && (line[m-1] == '\n' || line[m-1] == '\r')) line[--m] = '\0';
            handle_cmd(line, resp, sizeof(resp));
            sendto(g_udp_fd, resp, strlen(resp), 0,
                   (struct sockaddr *)&sa2, sl2);
            if (strcmp(line, "SHUTDOWN") == 0) break;
        } else {
            /* 非 rudp 也非文本 (stray ACK / 坏包): 取走丢弃 */
            struct sockaddr_in sa3; socklen_t sl3 = sizeof(sa3);
            recvfrom(g_udp_fd, peek, sizeof(peek), 0,
                     (struct sockaddr *)&sa3, &sl3);
        }
    }
    return NULL;
}

/* ===================== 数据源线程 + worker ===================== */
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
    char c = 1;
    ssize_t wn = write(g_self_pipe[1], &c, 1);
    (void)wn;
}

static void *data_thread(void *arg) {
    (void)arg;
    while (!g_shutdown) {
        if (!g_stats.running) { usleep(10000); continue; }
        while (g_tp && tp_pending(g_tp) > g_stats.workers * 4
               && !g_shutdown && g_stats.running) usleep(2000);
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
    ber_result_t res;
    if (compute_ber(g_tx_path, g_rx_buf, g_rx_len, &res) != 0) {
        fprintf(stderr, "warmup compute_ber failed\n"); exit(1);
    }
    pthread_mutex_lock(&g_stats.lock);
    g_stats.blocks = 1; g_stats.bytes = (long)g_rx_len;
    g_stats.bits = res.bits; g_stats.err = res.err; g_stats.ber = res.ber;
    g_stats.npkts = res.npkts; g_stats.stride = res.stride; g_stats.phase = res.phase;
    clock_gettime(CLOCK_MONOTONIC, &g_stats.tp_last);
    g_stats.tp_last_blocks = 1;
    pthread_mutex_unlock(&g_stats.lock);
}

/* ===================== main ===================== */
int main(int argc, char **argv) {
    int port = DEFAULT_PORT, workers = DEFAULT_WORKERS;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc)        port = atoi(argv[++i]);
        else if (strcmp(argv[i], "--workers") == 0 && i + 1 < argc) workers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--data") == 0 && i + 1 < argc)    g_data_path = argv[++i];
        else if (strcmp(argv[i], "--tx") == 0 && i + 1 < argc)      g_tx_path = argv[++i];
        else { fprintf(stderr, "unknown arg: %s\n", argv[i]); return 1; }
    }
    if (workers < 1) workers = 1;

    signal(SIGPIPE, SIG_IGN);
    pthread_mutex_init(&g_stats.lock, NULL);
    g_stats.workers = workers;

    if (pipe(g_self_pipe) < 0) { perror("pipe"); return 1; }
    fcntl(g_self_pipe[0], F_SETFL, O_NONBLOCK);

    warmup();
    g_tp = tp_create(workers);

    /* TCP 监听 */
    if (sock_listen(SOCK_TCP, port, &g_listen_fd) < 0) { perror("tcp listen"); return 1; }
    fcntl(g_listen_fd, F_SETFL, O_NONBLOCK);
    /* UDP 绑定 (同端口, 协议栈不冲突) */
    if (sock_listen(SOCK_UDP, port, &g_udp_fd) < 0) { perror("udp bind"); return 1; }
    rudp_init(&g_rudp, g_udp_fd, NULL, 0);
    g_rudp.recv_timeout_ms = 500;  /* udp_thread 可超时退出, 避免 SHUTDOWN 后 join 挂死 */
    {   /* 让 peek 用的直接 recvfrom 也带 500ms 超时 (rudp 路径会把超时恢复成此值) */
        struct timeval tv = {0, 500000};
        setsockopt(g_udp_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }

    pthread_t dt, ut;
    pthread_create(&dt, NULL, data_thread, NULL);
    pthread_create(&ut, NULL, udp_thread, NULL);

    fprintf(stderr,
        "[ctrl_server] tcp+udp port=%d workers=%d data=%s tx=%s | "
        "baseline: ber=%.3e err=%ld bits=%ld pkts=%d (warmed up)\n",
        port, workers, g_data_path, g_tx_path,
        g_stats.ber, g_stats.err, g_stats.bits, g_stats.npkts);

    event_loop();

    g_shutdown = 1;
    g_stats.running = 0;
    /* udp_thread 靠 500ms 超时感知 g_shutdown 退出, 无需唤醒包 */
    pthread_join(dt, NULL);
    pthread_join(ut, NULL);
    if (g_tp) { tp_shutdown(g_tp); g_tp = NULL; }
    close(g_listen_fd); close(g_udp_fd);
    close(g_self_pipe[0]); close(g_self_pipe[1]);
    for (int i = 0; i < g_nconns; i++) close(g_conns[i].fd);
    free(g_rx_buf);
    pthread_mutex_destroy(&g_stats.lock);
    return 0;
}
