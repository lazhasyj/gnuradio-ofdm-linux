#ifndef L8_BER_H
#define L8_BER_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int    stride;
    int    phase;
    int    npkts;
    long   bits;
    long   err;
    double ber;
} ber_result_t;

/* 从 tx_path 读前 2000 字节作参考模板, 对 rx[0..rx_len) 计算 BER.
 * 算法与 ber_calc.py / ber_calc.c 逐行一致. 返回 0 成功. */
int compute_ber(const char *tx_path, const uint8_t *rx, size_t rx_len, ber_result_t *out);

#endif
