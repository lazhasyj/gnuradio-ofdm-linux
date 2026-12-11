/*
 * ber.c — Level 8: BER 计算库 (从 ber_calc.c 提取, 算法逐行复刻 ber_calc.py)
 * 由 ipc_bench.c 的消费进程调用: 经 IPC 收到的 rx 字节流 → 算 BER, 验证与基线一致.
 */
#include "ber.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PERIOD  1000
#define PKT     96
#define REF_LEN (2 * PERIOD)          /* ref = tx[:2000] */
#define REF_WIN (REF_LEN - PKT + 1)   /* sliding_window_view(ref, PKT) 窗口数 = 1905 */

static int popcount[256];
static int popcount_inited = 0;

static void init_popcount(void)
{
    if (popcount_inited) return;
    for (int i = 0; i < 256; i++) {
        int n = 0, x = i;
        while (x) { n += x & 1; x >>= 1; }
        popcount[i] = n;
    }
    popcount_inited = 1;
}

/* best_match: 复刻 np.argmax(np.sum(refw == blk, axis=1))
 * 严格大于更新 → 取第一个最大值 */
static void best_match(const uint8_t *ref, const uint8_t *blk, int *out_max, int *out_off)
{
    int best = -1, best_off = 0;
    for (int roff = 0; roff < REF_WIN; roff++) {
        int cnt = 0;
        for (int b = 0; b < PKT; b++) {
            if (blk[b] == ref[roff + b]) cnt++;
        }
        if (cnt > best) {
            best = cnt;
            best_off = roff;
        }
    }
    *out_max = best;
    *out_off = best_off;
}

int compute_ber(const char *tx_path, const uint8_t *rx, size_t rx_len, ber_result_t *out)
{
    init_popcount();
    memset(out, 0, sizeof(*out));

    uint8_t ref[REF_LEN];
    FILE *f = fopen(tx_path, "rb");
    if (!f) { perror("compute_ber: open tx"); return -1; }
    size_t tr = fread(ref, 1, REF_LEN, f);
    fclose(f);
    if (tr < REF_LEN) { fprintf(stderr, "compute_ber: tx too short %zu\n", tr); return -1; }

    if (rx_len < PKT) {
        out->stride = 100; out->phase = 0; out->npkts = 0;
        return 0;
    }

    /* ---------- 1) 检测步长 ---------- */
    size_t seg_len = (rx_len < 1500) ? rx_len : 1500;
    int stride = 100;
    if (seg_len > PKT) {
        int n_seg_win = (int)(seg_len - PKT + 1);
        int *scores = (int *)calloc(n_seg_win, sizeof(int));
        if (!scores) { perror("calloc scores"); return -1; }
        for (int i = 0; i < n_seg_win; i++) {
            int best = 0;
            for (int roff = 0; roff < REF_WIN; roff++) {
                int cnt = 0;
                for (int b = 0; b < PKT; b++) {
                    if (rx[i + b] == ref[roff + b]) cnt++;
                }
                if (cnt > best) best = cnt;
            }
            scores[i] = best;
        }
        int peaks[2000];
        int npeaks = 0;
        for (int i = 1; i < n_seg_win - 1; i++) {
            if (scores[i] >= 60 && scores[i] >= scores[i - 1] && scores[i] >= scores[i + 1]) {
                if (npeaks < 2000) peaks[npeaks++] = i;
            }
        }
        if (npeaks >= 2) {
            int diffs[2000];
            int ndiff = 0;
            for (int i = 1; i < npeaks; i++) diffs[ndiff++] = peaks[i] - peaks[i - 1];
            for (int i = 0; i < ndiff - 1; i++)
                for (int j = i + 1; j < ndiff; j++)
                    if (diffs[j] < diffs[i]) { int t = diffs[i]; diffs[i] = diffs[j]; diffs[j] = t; }
            int best_cnt = 0, best_val = diffs[0];
            int cur_val = diffs[0], cur_cnt = 1;
            for (int i = 1; i < ndiff; i++) {
                if (diffs[i] == cur_val) {
                    cur_cnt++;
                } else {
                    if (cur_cnt > best_cnt) { best_cnt = cur_cnt; best_val = cur_val; }
                    cur_val = diffs[i];
                    cur_cnt = 1;
                }
            }
            if (cur_cnt > best_cnt) { best_cnt = cur_cnt; best_val = cur_val; }
            stride = best_val;
        }
        free(scores);
        if (!(stride >= 80 && stride <= 120)) stride = 100;
    }

    /* ---------- 2) 暴力搜相位 ---------- */
    int    best_phase = 0;
    double best_avg   = -1.0;
    for (int phase = 0; phase < stride; phase++) {
        long tot = 0;
        int  cnt = 0;
        size_t o = (size_t)phase;
        while (o + PKT <= rx_len) {
            int m, off;
            best_match(ref, rx + o, &m, &off);
            if (m < 40) break;
            tot += m;
            cnt++;
            o += stride;
        }
        if (cnt > 0) {
            double avg = (double)tot / (double)cnt;
            if (avg > best_avg) {
                best_avg = avg;
                best_phase = phase;
            }
        }
    }

    /* ---------- 3) 算 BER ---------- */
    long total_bits = 0, total_err = 0;
    int  npkts = 0;
    size_t o = (size_t)best_phase;
    while (o + PKT <= rx_len) {
        int m, off;
        best_match(ref, rx + o, &m, &off);
        if (m < 40) break;
        for (int b = 0; b < PKT; b++) {
            total_err += popcount[rx[o + b] ^ ref[off + b]];
        }
        total_bits += (long)PKT * 8;
        npkts++;
        o += stride;
    }
    out->stride = stride;
    out->phase  = best_phase;
    out->npkts  = npkts;
    out->bits   = total_bits;
    out->err    = total_err;
    out->ber    = (total_bits > 0) ? (double)total_err / (double)total_bits : 0.0;
    return 0;
}
