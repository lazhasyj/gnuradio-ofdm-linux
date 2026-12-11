/*
 * sock.c —— Level 10 通用 socket 封装层 (TCP + UDP 统一接口)
 *
 * TCP: 行协议 ('\n' 分隔), line_conn 处理粘包/分片
 * UDP: 每数据报一条消息, 天然有边界; 可靠性由上层 rudp 保证
 * 公共: 忽略 SIGPIPE, SO_REUSEADDR, UDP 调大 SO_RCVBUF
 *
 * 编译: gcc -O2 -Wall -c sock.c
 */
#define _GNU_SOURCE
#include "sock.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <netdb.h>
#include <arpa/inet.h>

static void sock_init(void) {
    static int done = 0;
    if (!done) { signal(SIGPIPE, SIG_IGN); done = 1; }
}

int sock_listen(proto_t p, int port, int *out_fd) {
    sock_init();
    int type = (p == SOCK_TCP) ? SOCK_STREAM : SOCK_DGRAM;
    int fd = socket(AF_INET, type, 0);
    if (fd < 0) return -1;
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    if (p == SOCK_UDP) {
        int rcv = 1 << 20;  /* 1MB 接收缓冲, 减少高并发丢包 */
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
    }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { close(fd); return -1; }
    if (p == SOCK_TCP && listen(fd, 128) < 0) { close(fd); return -1; }
    *out_fd = fd;
    return 0;
}

int sock_accept(int srv_fd, net_addr_t *cli) {
    struct sockaddr_in sa;
    socklen_t slen = sizeof(sa);
    int cfd = accept(srv_fd, (struct sockaddr *)&sa, &slen);
    if (cfd >= 0 && cli) { cli->addr = sa; cli->len = slen; }
    return cfd;
}

int sock_connect(proto_t p, const char *host, int port, int *out_fd, net_addr_t *srv) {
    sock_init();
    struct hostent *he = gethostbyname(host);
    if (!he) return -1;
    int type = (p == SOCK_TCP) ? SOCK_STREAM : SOCK_DGRAM;
    int fd = socket(AF_INET, type, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    memcpy(&sa.sin_addr, he->h_addr, (size_t)he->h_length);
    sa.sin_port = htons((uint16_t)port);
    if (p == SOCK_TCP && connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd); return -1;
    }
    if (srv) { srv->addr = sa; srv->len = sizeof(sa); }
    *out_fd = fd;
    return 0;
}

void line_conn_init(line_conn_t *c, int fd) {
    c->fd = fd;
    c->rlen = 0;
}

int line_conn_readline(line_conn_t *c, char *out, int outsz) {
    for (;;) {
        for (int i = 0; i < c->rlen; i++) {
            if (c->rbuf[i] == '\n') {
                int n = i;
                if (n > 0 && c->rbuf[i - 1] == '\r') n--;  /* 去 \r */
                int cp = (n < outsz - 1) ? n : (outsz - 1);
                memcpy(out, c->rbuf, (size_t)cp);
                out[cp] = '\0';
                int remain = c->rlen - (i + 1);
                if (remain > 0) memmove(c->rbuf, c->rbuf + i + 1, (size_t)remain);
                c->rlen = remain;
                return 1;
            }
        }
        if (c->rlen >= (int)sizeof(c->rbuf)) c->rlen = 0;  /* 异常: 缓冲满无换行, 丢弃 */
        ssize_t n = recv(c->fd, c->rbuf + c->rlen, sizeof(c->rbuf) - (size_t)c->rlen, 0);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) return 0;  /* 对端关闭 */
        c->rlen += (int)n;
    }
}

int line_conn_writeline(int fd, const char *line) {
    char buf[2048];
    int n = snprintf(buf, sizeof(buf), "%s\n", line);
    if (n < 0) return -1;
    size_t len = (n < (int)sizeof(buf)) ? (size_t)n : (sizeof(buf) - 1);
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        sent += (size_t)w;
    }
    return (int)len;
}

int udp_recvfrom(int fd, void *buf, int bufsz, net_addr_t *from) {
    struct sockaddr_in sa;
    socklen_t slen = sizeof(sa);
    ssize_t n = recvfrom(fd, buf, bufsz, 0, (struct sockaddr *)&sa, &slen);
    if (n < 0) return -1;
    if (from) { from->addr = sa; from->len = slen; }
    return (int)n;
}

int udp_sendto(int fd, const void *buf, int len, const net_addr_t *to) {
    if (!to) return -1;
    ssize_t n = sendto(fd, buf, len, 0, (struct sockaddr *)&to->addr, to->len);
    return (n < 0) ? -1 : (int)n;
}
