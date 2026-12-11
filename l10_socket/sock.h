#ifndef L10_SOCK_H
#define L10_SOCK_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <netinet/in.h>

typedef enum { SOCK_TCP = 0, SOCK_UDP = 1 } proto_t;

typedef struct {
    struct sockaddr_in addr;
    socklen_t          len;
} net_addr_t;

/* 服务端: TCP 返回 listen fd, UDP 返回 bind 后 fd. 成功 0, 失败 -1. */
int sock_listen(proto_t p, int port, int *out_fd);

/* TCP: accept 一个连接, 写入 cli 地址(可为 NULL). 返回 client fd, 失败 -1. */
int sock_accept(int srv_fd, net_addr_t *cli);

/* 客户端: TCP 返回已连接 fd; UDP 返回 fd 并把服务端地址写入 srv(用于 sendto).
 * 成功 0, 失败 -1. */
int sock_connect(proto_t p, const char *host, int port, int *out_fd, net_addr_t *srv);

/* ---- TCP 行协议粘包处理 ---- */
typedef struct {
    int  fd;
    char rbuf[2048];
    int  rlen;
} line_conn_t;

void line_conn_init(line_conn_t *c, int fd);
/* 读一行到 out (不含 '\n', 自动去 '\r'). 返回 1=完整行, 0=对端关闭, -1=错误.
 * 不完整数据留在 c->rbuf 下次继续 (处理粘包/分片). */
int  line_conn_readline(line_conn_t *c, char *out, int outsz);
/* 写一行 (自动追加 '\n'), 保证全部发出. 返回字节数, -1 错误. */
int  line_conn_writeline(int fd, const char *line);

/* ---- UDP 原语 ---- */
int udp_recvfrom(int fd, void *buf, int bufsz, net_addr_t *from);
int udp_sendto(int fd, const void *buf, int len, const net_addr_t *to);

#endif
