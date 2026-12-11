/*
 * ctrl_client.c —— Level 10 双协议控制客户端 (TCP + UDP)
 *
 * 用法:
 *   ./ctrl_client [--proto tcp|udp] <host> <port> <command> [args...]
 *   默认 tcp (兼容 L9). 例:
 *     ./ctrl_client 127.0.0.1 16101 STATUS
 *     ./ctrl_client --proto udp 127.0.0.1 16101 STATUS
 *     ./ctrl_client --proto udp 127.0.0.1 16101 SET_WORKERS 8
 *
 * 编译: gcc -O2 -Wall -o ctrl_client ctrl_client.c rudp.c sock.c -lpthread
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sock.h"
#include "rudp.h"

int main(int argc, char **argv) {
    const char *proto = "tcp";
    const char *pos[16];
    int npos = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--proto") == 0 && i + 1 < argc) { proto = argv[++i]; continue; }
        if (npos < 16) pos[npos++] = argv[i];
    }
    if (npos < 3 || (strcmp(proto, "tcp") != 0 && strcmp(proto, "udp") != 0)) {
        fprintf(stderr, "usage: %s [--proto tcp|udp] <host> <port> <command> [args...]\n", argv[0]);
        return 1;
    }
    const char *host = pos[0];
    int port = atoi(pos[1]);
    char cmd[1024];
    cmd[0] = '\0';
    for (int i = 2; i < npos; i++) {
        if (i > 2) strncat(cmd, " ", sizeof(cmd) - strlen(cmd) - 1);
        strncat(cmd, pos[i], sizeof(cmd) - strlen(cmd) - 1);
    }

    int fd; net_addr_t srv;
    if (strcmp(proto, "tcp") == 0) {
        if (sock_connect(SOCK_TCP, host, port, &fd, &srv) < 0) { perror("tcp connect"); return 1; }
        if (line_conn_writeline(fd, cmd) < 0) { perror("send"); return 1; }
        line_conn_t lc; line_conn_init(&lc, fd);
        char resp[2048];
        if (line_conn_readline(&lc, resp, sizeof(resp)) != 1) { fprintf(stderr, "no response\n"); return 1; }
        printf("%s\n", resp);
        close(fd);
    } else {
        if (sock_connect(SOCK_UDP, host, port, &fd, &srv) < 0) { perror("udp socket"); return 1; }
        rudp_t r; rudp_init(&r, fd, &srv, 0);
        if (rudp_send(&r, cmd, (int)strlen(cmd)) < 0) { fprintf(stderr, "rudp_send failed\n"); return 1; }
        char resp[2048];
        int n = rudp_recv(&r, resp, sizeof(resp));
        if (n <= 0) { fprintf(stderr, "no response (timeout/error)\n"); return 1; }
        resp[n] = '\0';
        printf("%s\n", resp);
        close(fd);
    }
    return 0;
}
