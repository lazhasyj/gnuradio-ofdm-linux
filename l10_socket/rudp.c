/*
 * rudp.c —— Level 10 可靠 UDP 层 (停等协议)
 *
 * 包格式 (网络字节序, 手动打包避免对齐):
 *   DATA: [seq:4][type=0:1][dlen:2][payload:dlen][crc16:2]
 *   ACK : [seq:4][type=1:1][crc16:2]
 * crc 覆盖 type 字段及其之前所有字段 (+ DATA 的 payload).
 *
 * 编译: gcc -O2 -Wall -c rudp.c  (需 sock.c 同编)
 */
#define _GNU_SOURCE
#include "rudp.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/socket.h>

#define TYPE_DATA 0
#define TYPE_ACK  1
#define HDR_LEN   7   /* seq4+type1+dlen2 */
#define ACK_LEN   7   /* seq4+type1+crc2 */
#define PKT_MAX   (HDR_LEN + RUDP_MAX_PAYLOAD + 2)

static uint16_t crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

static void set_rcvtimeo(int fd, int ms) {
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}

static int addr_eq(const net_addr_t *a, const net_addr_t *b) {
    return a->addr.sin_addr.s_addr == b->addr.sin_addr.s_addr &&
           a->addr.sin_port == b->addr.sin_port;
}

int rudp_init(rudp_t *r, int fd, const net_addr_t *peer, int loss_pct) {
    r->fd = fd;
    if (peer) r->peer = *peer; else memset(&r->peer, 0, sizeof(r->peer));
    r->tx_seq = 1;
    r->has_last = 0;
    r->loss_pct = (loss_pct < 0) ? 0 : (loss_pct > 100 ? 100 : loss_pct);
    r->timeout_ms = 200;
    r->max_retx = 10;
    r->recv_timeout_ms = 0;  /* 默认永久阻塞 */
    return 0;
}

int rudp_send(rudp_t *r, const char *data, int len) {
    if (len < 0 || len > RUDP_MAX_PAYLOAD) return -1;
    uint8_t pkt[PKT_MAX];
    uint32_t seq = r->tx_seq++;
    pkt[0] = (uint8_t)(seq >> 24); pkt[1] = (uint8_t)(seq >> 16);
    pkt[2] = (uint8_t)(seq >> 8);  pkt[3] = (uint8_t)seq;
    pkt[4] = TYPE_DATA;
    pkt[5] = (uint8_t)(len >> 8);  pkt[6] = (uint8_t)len;
    memcpy(pkt + HDR_LEN, data, (size_t)len);
    uint16_t crc = crc16(pkt, (size_t)(HDR_LEN + len));
    pkt[HDR_LEN + len] = (uint8_t)(crc >> 8);
    pkt[HDR_LEN + len + 1] = (uint8_t)crc;
    int plen = HDR_LEN + len + 2;

    set_rcvtimeo(r->fd, r->timeout_ms);
    int ok = -1;
    for (int attempt = 0; attempt <= r->max_retx; attempt++) {
        if (r->loss_pct <= 0 || rand() % 100 >= r->loss_pct)
            udp_sendto(r->fd, pkt, plen, &r->peer);
        uint8_t abuf[64];
        net_addr_t from;
        int n = udp_recvfrom(r->fd, abuf, sizeof(abuf), &from);
        if (n >= ACK_LEN && abuf[4] == TYPE_ACK) {
            uint16_t rcrc = (uint16_t)((abuf[5] << 8) | abuf[6]);
            if (crc16(abuf, 5) == rcrc) {
                uint32_t aseq = ((uint32_t)abuf[0] << 24) | ((uint32_t)abuf[1] << 16)
                              | ((uint32_t)abuf[2] << 8)  | (uint32_t)abuf[3];
                if (aseq == seq) { ok = len; break; }
            }
        }
        /* 超时/错包: 重传 */
    }
    set_rcvtimeo(r->fd, r->recv_timeout_ms);  /* 恢复外层设定 (0=永久阻塞; 服务端=500ms) */
    return ok;
}

int rudp_recv(rudp_t *r, char *buf, int bufsz) {
    uint8_t pkt[PKT_MAX];
    if (r->recv_timeout_ms > 0) set_rcvtimeo(r->fd, r->recv_timeout_ms);
    for (;;) {
        net_addr_t from;
        int n = udp_recvfrom(r->fd, pkt, sizeof(pkt), &from);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                set_rcvtimeo(r->fd, r->recv_timeout_ms);  /* 保持外层设定的超时 */
                return 0;  /* 超时无数据 */
            }
            if (errno == EINTR) continue;
            continue;
        }
        if (n < HDR_LEN + 2) continue;
        if (pkt[4] != TYPE_DATA) continue;  /* 忽略 ACK (那是 rudp_send 收的) */
        uint16_t dlen = (uint16_t)((pkt[5] << 8) | pkt[6]);
        if (dlen > RUDP_MAX_PAYLOAD || n < HDR_LEN + dlen + 2) continue;
        uint16_t crc = (uint16_t)((pkt[HDR_LEN + dlen] << 8) | pkt[HDR_LEN + dlen + 1]);
        if (crc16(pkt, (size_t)(HDR_LEN + dlen)) != crc) continue;  /* 坏包丢弃 */
        uint32_t seq = ((uint32_t)pkt[0] << 24) | ((uint32_t)pkt[1] << 16)
                     | ((uint32_t)pkt[2] << 8)  | (uint32_t)pkt[3];
        /* 回 ACK (无论新旧, 帮发送方停止重传) */
        uint8_t ack[ACK_LEN];
        memcpy(ack, pkt, 4);
        ack[4] = TYPE_ACK;
        uint16_t acrc = crc16(ack, 5);
        ack[5] = (uint8_t)(acrc >> 8); ack[6] = (uint8_t)acrc;
        udp_sendto(r->fd, ack, ACK_LEN, &from);
        r->peer = from;  /* 更新对端, 后续 rudp_send 回给正确来源 */
        /* 去重: 同来源 + 同序号 = 重传, 只回 ACK 不重复交付.
         * 用 (来源,序号) 而非全局递增期望, 兼容短连接 (客户端每次新进程/新端口序号从1开始). */
        int dup = r->has_last && addr_eq(&from, &r->last_from) && seq == r->last_seq;
        if (!dup) {
            r->last_from = from;
            r->last_seq = seq;
            r->has_last = 1;
            int cp = (dlen < bufsz) ? dlen : (bufsz - 1);
            memcpy(buf, pkt + HDR_LEN, (size_t)cp);
            buf[cp] = '\0';
            return cp;
        }
        /* 重复包: 已回 ACK, 不交付 */
    }
}
