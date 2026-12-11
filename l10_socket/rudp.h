#ifndef L10_RUDP_H
#define L10_RUDP_H

#include "sock.h"
#include <stdint.h>

/* 可靠 UDP (停等协议): 序号 + ACK + 超时重传 + CRC16 + 去重
 * 单包 payload ≤ RUDP_MAX_PAYLOAD, 命令行协议足够用.
 * 请求-响应模式 (非全双工同时收发). */

#define RUDP_MAX_PAYLOAD 1400

typedef struct {
    int        fd;
    net_addr_t peer;          /* 对端地址 (发送用; recv 后会被更新为来源) */
    uint32_t   tx_seq;        /* 下一个发送序号 */
    net_addr_t last_from;     /* 最近交付的来源地址 (去重用) */
    uint32_t   last_seq;      /* 最近交付的序号 (去重用) */
    int        has_last;      /* 是否有 last 记录 */
    int        loss_pct;        /* 发送丢包模拟 0-100 (测试用) */
    int        timeout_ms;      /* ACK 超时 */
    int        max_retx;        /* 最大重传次数 */
    int        recv_timeout_ms; /* recv 超时 (0=永久阻塞; >0 时超时返回 0, 供外层查 shutdown) */
} rudp_t;

int  rudp_init(rudp_t *r, int fd, const net_addr_t *peer, int loss_pct);
int  rudp_send(rudp_t *r, const char *data, int len);  /* 可靠发送一帧, 返回 len 或 -1 */
int  rudp_recv(rudp_t *r, char *buf, int bufsz);       /* 接收一帧: 返回长度, 0=超时无数据, -1=错误 */

#endif
