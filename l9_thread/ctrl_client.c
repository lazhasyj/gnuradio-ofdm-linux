/*
 * ctrl_client.c —— Level 9 控制客户端
 *
 * 用法:
 *   单次命令: ./ctrl_client <host> <port> <command>   (发一条, 打印响应, 退出)
 *   交互模式: ./ctrl_client <host> <port>             (从 stdin 读行, 逐行发送)
 *
 * 编译: gcc -O2 -Wall -o ctrl_client ctrl_client.c
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

static int read_response(int fd) {
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 0) return 0;
    buf[n] = '\0';
    printf("%s", buf);
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <host> <port> [command]\n", argv[0]);
        return 1;
    }
    const char *host = argv[1];
    int port = atoi(argv[2]);

    struct hostent *he = gethostbyname(host);
    if (!he) { fprintf(stderr, "gethostbyname %s failed\n", host); return 1; }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    memcpy(&sa.sin_addr, he->h_addr, (size_t)he->h_length);
    sa.sin_port = htons((uint16_t)port);

    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        perror("connect");
        close(fd);
        return 1;
    }

    if (argc >= 4) {
        char line[1024];
        line[0] = '\0';
        for (int i = 3; i < argc; i++) {
            if (i > 3) strncat(line, " ", sizeof(line) - strlen(line) - 1);
            strncat(line, argv[i], sizeof(line) - strlen(line) - 1);
        }
        strncat(line, "\n", sizeof(line) - strlen(line) - 1);
        ssize_t wn = write(fd, line, strlen(line));
        (void)wn;
        read_response(fd);
    } else {
        char ibuf[1024];
        while (fgets(ibuf, sizeof(ibuf), stdin)) {
            ssize_t wn = write(fd, ibuf, strlen(ibuf));
            (void)wn;
            if (!read_response(fd)) break;
            if (strncmp(ibuf, "SHUTDOWN", 8) == 0 || strncmp(ibuf, "QUIT", 4) == 0) break;
        }
    }
    close(fd);
    return 0;
}
