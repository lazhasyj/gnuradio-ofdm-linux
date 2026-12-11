/*
 * ber_calc.c — Level 8 阶段1
 * 逐行复刻 ber_calc.py 的 BER 算法（步长检测 → 相位搜索 → BER 计算），
 * 用于验证：C 版结果与 Python 版完全一致。
 *
 * 用法: ./ber_calc_c [tx_path rx_path]   默认读 data/ber_tx.dat data/ber_rx.dat
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define PERIOD  1000
#define PKT     96
#define REF_LEN (2 * PERIOD)          /* ref = tx[:2000] */
#define REF_WIN (REF_LEN - PKT + 1)   /* sliding_window_view(ref, PKT) 窗口数 = 1905 */

static uint8_t  tx[REF_LEN];         /* 参考模板 */
static uint8_t *rx = NULL;
static size_t   rx_len = 0;
static int      popcount[256];

static void init_popcount(void)
{
    for (int i = 0; i < 256; i++) {
        int n = 0, x = i;
        while (x) { n += x & 1; x >>= 1; }
        popcount[i] = n;
    }
}

/* best_match: 复刻 np.argmax(np.sum(refw == blk, axis=1))
 * 返回 (max_match, first_argmax_offset) —— 严格大于更新，保证取第一个最大值 */
static void best_match(const uint8_t *blk, int *out_max, int *out_off)
{
    int best = -1, best_off = 0;
    for (int roff = 0; roff < REF_WIN; roff++) {
        int cnt = 0;
        for (int b = 0; b < PKT; b++) {
            if (blk[b] == tx[roff + b]) cnt++;
        }
        if (cnt > best) {
            best = cnt;
            best_off = roff;
        }
    }
    *out_max = best;
    *out_off = best_off;
}

int main(int argc, char **argv)
{
    init_popcount();
    const char *tx_path = "data/ber_tx.dat";
    const char *rx_path = "data/ber_rx.dat";
    if (argc > 2) { tx_path = argv[1]; rx_path = argv[2]; }

    FILE *f = fopen(tx_path, "rb");
    if (!f) { perror("open tx"); return 1; }
    size_t tr = fread(tx, 1, REF_LEN, f);
    fclose(f);
    if (tr < REF_LEN) { fprintf(stderr, "tx too short: %zu\n", tr); return 1; }

    f = fopen(rx_path, "rb");
    if (!f) { perror("open rx"); return 1; }
    fseek(f, 0, SEEK_END);
    rx_len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    rx = (uint8_t *)malloc(rx_len ? rx_len : 1);
    if (!rx) { perror("malloc rx"); return 1; }
    size_t rr = fread(rx, 1, rx_len, f);
    fclose(f);
    if (rr != rx_len) { fprintf(stderr, "rx short read %zu/%zu\n", rr, rx_len); return 1; }

    if (rx_len < PKT) {
        printf("[C] 无有效数据 (rx仅%zu字节)\n", rx_len);
        free(rx);
        return 0;
    }

    /* ---------- 1) 检测步长 ---------- */
    size_t seg_len = (rx_len < 1500) ? rx_len : 1500;
    int stride = 100;
    if (seg_len > PKT) {
        int n_seg_win = (int)(seg_len - PKT + 1);
        int *scores = (int *)calloc(n_seg_win, sizeof(int));
        if (!scores) { perror("calloc scores"); return 1; }
        /* scores[i] = max over roff of match(rx[i:i+PKT], ref[roff:roff+PKT]) */
        for (int i = 0; i < n_seg_win; i++) {
            int best = 0;
            for (int roff = 0; roff < REF_WIN; roff++) {
                int cnt = 0;
                for (int b = 0; b < PKT; b++) {
                    if (rx[i + b] == tx[roff + b]) cnt++;
                }
                if (cnt > best) best = cnt;
            }
            scores[i] = best;
        }
        /* peaks: score>=60 且 >= 左右邻居 */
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
            /* 排序（复刻 np.unique 的排序行为） */
            for (int i = 0; i < ndiff - 1; i++)
                for (int j = i + 1; j < ndiff; j++)
                    if (diffs[j] < diffs[i]) { int t = diffs[i]; diffs[i] = diffs[j]; diffs[j] = t; }
            /* 找众数，并列取最小值（排序后第一个达到最大计数者） */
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
            best_match(rx + o, &m, &off);
            if (m < 40) break;
            tot += m;
            cnt++;
            o += stride;
        }
        if (cnt > 0) {
            double avg = (double)tot / (double)cnt;
            if (avg > best_avg) {     /* 严格大于 → 第一个最大值 */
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
        best_match(rx + o, &m, &off);
        if (m < 40) break;
        for (int b = 0; b < PKT; b++) {
            total_err += popcount[rx[o + b] ^ tx[off + b]];
        }
        total_bits += (long)PKT * 8;
        npkts++;
        o += stride;
    }
    double ber = (total_bits > 0) ? (double)total_err / (double)total_bits : 0.0;
    printf("[C] stride=%d phase=%d npkts=%d bits=%ld err=%ld BER=%.3e\n",
           stride, best_phase, npkts, total_bits, total_err, ber);

    free(rx);
    return 0;
}
