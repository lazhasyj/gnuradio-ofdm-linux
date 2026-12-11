/*
 * rudp_test.c —— rudp 可靠层独立测试
 *   1) 无丢包: 发 1 条, 回显正确
 *   2) 30% 丢包: 发 1 条, 重传仍能正确交付
 *   3) 连续 5 条 + 30% 丢包: 顺序正确、无重复、无丢失
 * 编译: gcc -O2 -Wall -o rudp_test rudp_test.c rudp.c sock.c -lpthread
 */
#define _GNU_SOURCE
#include "rudp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <stdint.h>

#define PORT 16200

static void *server(void *arg) {
    int port = (int)(intptr_t)arg;
    int srv;
    if (sock_listen(SOCK_UDP, port, &srv) < 0) { perror("server bind"); return NULL; }
    rudp_t r;
    rudp_init(&r, srv, NULL, 0);
    char buf[2048];
    for (int i = 0; i < 8; i++) {
        int n = rudp_recv(&r, buf, sizeof(buf));
        if (n <= 0) break;
        char resp[2100];
        snprintf(resp, sizeof(resp), "ECHO:%s", buf);
        rudp_send(&r, resp, (int)strlen(resp));
    }
    close(srv);
    return NULL;
}

static void start_server(int port) {
    pthread_t th;
    pthread_create(&th, NULL, server, (void *)(intptr_t)port);
    pthread_detach(th);
    usleep(120000);  /* 等 bind */
}

static int client_roundtrip(int port, int loss, const char *msg) {
    int fd; net_addr_t srv;
    if (sock_connect(SOCK_UDP, "127.0.0.1", port, &fd, &srv) < 0) return -1;
    rudp_t r;
    rudp_init(&r, fd, &srv, loss);
    if (rudp_send(&r, msg, (int)strlen(msg)) < 0) { close(fd); return -1; }
    char buf[2048];
    int n = rudp_recv(&r, buf, sizeof(buf));
    close(fd);
    if (n <= 0) return -1;
    char expect[2100];
    snprintf(expect, sizeof(expect), "ECHO:%s", msg);
    return (strcmp(buf, expect) == 0) ? 1 : 0;
}

int main(void) {
    srand((unsigned)time(NULL));
    int pass = 1;

    start_server(PORT);
    int r1 = client_roundtrip(PORT, 0, "PING-no-loss");
    printf("[1 无丢包] %s\n", r1 == 1 ? "PASS" : "FAIL");
    pass &= (r1 == 1);

    start_server(PORT + 1);
    int r2 = client_roundtrip(PORT + 1, 30, "PING-with-loss");
    printf("[2 30%%丢包] %s\n", r2 == 1 ? "PASS" : "FAIL");
    pass &= (r2 == 1);

    start_server(PORT + 2);
    int fd; net_addr_t srv;
    sock_connect(SOCK_UDP, "127.0.0.1", PORT + 2, &fd, &srv);
    rudp_t r; rudp_init(&r, fd, &srv, 30);
    int ok3 = 1;
    for (int i = 0; i < 5; i++) {
        char msg[64]; snprintf(msg, sizeof(msg), "MSG%d", i);
        if (rudp_send(&r, msg, (int)strlen(msg)) < 0) { ok3 = 0; break; }
        char buf[2048];
        if (rudp_recv(&r, buf, sizeof(buf)) <= 0) { ok3 = 0; break; }
        char expect[128]; snprintf(expect, sizeof(expect), "ECHO:MSG%d", i);
        if (strcmp(buf, expect) != 0) { ok3 = 0; break; }
    }
    close(fd);
    printf("[3 连续5条+30%%丢包] %s\n", ok3 ? "PASS" : "FAIL");
    pass &= ok3;

    printf("rudp_test: %s\n", pass ? "ALL PASS" : "FAIL");
    return pass ? 0 : 1;
}
