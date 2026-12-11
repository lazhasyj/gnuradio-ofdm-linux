/*
 * sock_test.c —— sock 层独立回环测试 (TCP + UDP)
 * 编译: gcc -O2 -Wall -o sock_test sock_test.c sock.c -lpthread
 * 预期: [TCP] PASS / [UDP] PASS / [TCP 粘包] PASS / sock_test: ALL PASS
 */
#define _GNU_SOURCE
#include "sock.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

#define PORT 16199

/* ---------- TCP: 正常单行 ---------- */
static void *tcp_server(void *arg) {
    (void)arg;
    int srv;
    if (sock_listen(SOCK_TCP, PORT, &srv) < 0) { perror("tcp listen"); return NULL; }
    int cfd = sock_accept(srv, NULL);
    if (cfd < 0) { perror("tcp accept"); close(srv); return NULL; }
    line_conn_t lc; line_conn_init(&lc, cfd);
    char line[256];
    if (line_conn_readline(&lc, line, sizeof(line)) == 1)
        line_conn_writeline(cfd, "PONG");
    close(cfd); close(srv);
    return NULL;
}
static int tcp_test(void) {
    pthread_t th; pthread_create(&th, NULL, tcp_server, NULL);
    usleep(100000);
    int fd; net_addr_t srv;
    if (sock_connect(SOCK_TCP, "127.0.0.1", PORT, &fd, &srv) < 0) { perror("tcp connect"); return 0; }
    line_conn_writeline(fd, "PING");
    line_conn_t lc; line_conn_init(&lc, fd);
    char resp[256];
    int ok = (line_conn_readline(&lc, resp, sizeof(resp)) == 1) && strcmp(resp, "PONG") == 0;
    close(fd); pthread_join(th, NULL);
    printf("[TCP] %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

/* ---------- TCP 粘包: 一次 write 两行, 验证 readline 正确拆分 ---------- */
static void *tcp_sticky_server(void *arg) {
    (void)arg;
    int srv;
    if (sock_listen(SOCK_TCP, PORT + 1, &srv) < 0) return NULL;
    int cfd = sock_accept(srv, NULL);
    if (cfd < 0) { close(srv); return NULL; }
    line_conn_t lc; line_conn_init(&lc, cfd);
    char a[256], b[256];
    int r1 = line_conn_readline(&lc, a, sizeof(a));
    int r2 = line_conn_readline(&lc, b, sizeof(b));
    /* 把两行拼回去发 */
    char out[512];
    snprintf(out, sizeof(out), "%s|%s", (r1 == 1 ? a : "?"), (r2 == 1 ? b : "?"));
    line_conn_writeline(cfd, out);
    close(cfd); close(srv);
    return NULL;
}
static int tcp_sticky_test(void) {
    pthread_t th; pthread_create(&th, NULL, tcp_sticky_server, NULL);
    usleep(100000);
    int fd; net_addr_t srv;
    if (sock_connect(SOCK_TCP, "127.0.0.1", PORT + 1, &fd, &srv) < 0) return 0;
    /* 关键: 一次 send 发出两行 (粘包) */
    const char *two = "AAA\nBBB\n";
    send(fd, two, strlen(two), MSG_NOSIGNAL);
    line_conn_t lc; line_conn_init(&lc, fd);
    char resp[512];
    int ok = (line_conn_readline(&lc, resp, sizeof(resp)) == 1) && strcmp(resp, "AAA|BBB") == 0;
    close(fd); pthread_join(th, NULL);
    printf("[TCP 粘包] %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

/* ---------- UDP ---------- */
static void *udp_server(void *arg) {
    (void)arg;
    int srv;
    if (sock_listen(SOCK_UDP, PORT + 2, &srv) < 0) { perror("udp bind"); return NULL; }
    char buf[256]; net_addr_t from;
    int n = udp_recvfrom(srv, buf, sizeof(buf), &from);
    if (n > 0) {
        buf[n] = '\0';
        udp_sendto(srv, "PONG\n", 5, &from);
    }
    close(srv);
    return NULL;
}
static int udp_test(void) {
    pthread_t th; pthread_create(&th, NULL, udp_server, NULL);
    usleep(100000);
    int fd; net_addr_t srv;
    if (sock_connect(SOCK_UDP, "127.0.0.1", PORT + 2, &fd, &srv) < 0) { perror("udp"); return 0; }
    udp_sendto(fd, "PING\n", 5, &srv);
    char buf[256]; net_addr_t from;
    int n = udp_recvfrom(fd, buf, sizeof(buf), &from);
    int ok = (n > 0) && (strncmp(buf, "PONG", 4) == 0);
    close(fd); pthread_join(th, NULL);
    printf("[UDP] %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

int main(void) {
    int ok = tcp_test() && tcp_sticky_test() && udp_test();
    printf("sock_test: %s\n", ok ? "ALL PASS" : "FAIL");
    return ok ? 0 : 1;
}
