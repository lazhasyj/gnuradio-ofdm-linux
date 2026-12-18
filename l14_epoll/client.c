/*
 * client.c —— Level 14 控制客户端 (支持断线重连)
 *
 * 用法:
 *   单次命令:   ./l14_client <host> <port> <command...>
 *   交互模式:   ./l14_client <host> <port>
 *   重连压测:   ./l14_client --reconnect <host> <port> [cmd]
 *               断线后指数退避 (1s->2s->...->cap 30s) 自动重连
 *
 * 编译: cmake 构建
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

static int conn_wait = 1;  /* 重连退避秒数 */

static int do_connect(const char *host, int port) {
    struct hostent *he = gethostbyname(host);
    if (!he) { fprintf(stderr, "gethostbyname %s failed\n", host); return -1; }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    memcpy(&sa.sin_addr, he->h_addr, (size_t)he->h_length);
    sa.sin_port = htons((uint16_t)port);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { close(fd); return -1; }
    return fd;
}

static int read_response(int fd) {
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 0) return 0;
    buf[n] = '\0';
    printf("%s", buf);
    return 1;
}

static void send_line(int fd, const char *line) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s\n", line);
    write(fd, tmp, strlen(tmp));
}

/* ---- 单次 / 交互模式 (与 L9 client 行为一致) ---- */
static int mode_once(int argc, char **argv) {
    const char *host = argv[1];
    int port = atoi(argv[2]);
    int fd = do_connect(host, port);
    if (fd < 0) { perror("connect"); return 1; }
    if (argc >= 4) {
        char line[1024] = "";
        for (int i = 3; i < argc; i++) {
            if (i > 3) strncat(line, " ", sizeof(line) - strlen(line) - 1);
            strncat(line, argv[i], sizeof(line) - strlen(line) - 1);
        }
        send_line(fd, line);
        read_response(fd);
    } else {
        char ibuf[1024];
        while (fgets(ibuf, sizeof(ibuf), stdin)) {
            ibuf[strcspn(ibuf, "\r\n")] = '\0';
            send_line(fd, ibuf);
            if (!read_response(fd)) break;
            if (strncmp(ibuf, "SHUTDOWN", 8) == 0 || strncmp(ibuf, "QUIT", 4) == 0) break;
        }
    }
    close(fd);
    return 0;
}

/* ---- 断线重连模式: 循环发 cmd, 断开后退避重连 ---- */
static int mode_reconnect(const char *host, int port, const char *cmd) {
    int backoff = conn_wait;
    int fd = -1;
    long n_sent = 0, n_lost = 0;
    time_t t0 = time(NULL);
    for (;;) {
        if (fd < 0) {
            fd = do_connect(host, port);
            if (fd < 0) {
                fprintf(stderr, "[reconnect] connect failed, retry in %ds\n", backoff);
                sleep((unsigned)backoff);
                backoff = backoff * 2 > 30 ? 30 : backoff * 2;
                continue;
            }
            fprintf(stderr, "[reconnect] connected (was down ~%ds)\n", backoff);
            backoff = conn_wait;
            n_sent = 0;
        }
        send_line(fd, cmd);
        if (!read_response(fd)) {
            n_lost++;
            fprintf(stderr, "[reconnect] link lost (sent=%ld this session, total_lost=%ld), reconnecting...\n", n_sent, n_lost);
            close(fd); fd = -1;
            continue;
        }
        n_sent++;
        usleep(200000);  /* 5 Hz */
        if (time(NULL) - t0 > 120) { fprintf(stderr, "[reconnect] 120s demo done\n"); break; }
    }
    if (fd >= 0) close(fd);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--reconnect") == 0) {
        if (argc < 4) { fprintf(stderr, "usage: %s --reconnect <host> <port> [cmd]\n", argv[0]); return 1; }
        const char *cmd = argc >= 5 ? argv[4] : "STATUS";
        return mode_reconnect(argv[2], atoi(argv[3]), cmd);
    }
    if (argc < 3) {
        fprintf(stderr, "usage: %s <host> <port> [command...]  |  %s --reconnect <host> <port> [cmd]\n", argv[0], argv[0]);
        return 1;
    }
    return mode_once(argc, argv);
}
