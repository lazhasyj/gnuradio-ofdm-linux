/*
 * io_bench.c  --  Level 7: 对比 read 与 mmap 读文件的吞吐率
 *
 * 涉及正点原子《I.MX6U 嵌入式 Linux C 应用编程指南 V1.6》章节：
 *   第 2 章  文件 I/O 基础 (p44)   : open / read / close / lseek
 *   第 3 章  3.2 errno (p64)      : perror / strerror 错误处理
 *   第 5 章  5.2 stat / 5.3 fstat (p146): 获取文件大小
 *   第 7 章  7.2 时间 (p238)      : gettimeofday 微秒计时
 *   第 7 章  7.6 堆内存 (p262)    : malloc / free
 *   第 13 章 13.5 存储映射 I/O (p485): mmap / munmap / madvise
 *
 * 编译 : gcc -O2 -Wall -o io_bench io_bench.c
 * 用法 : ./io_bench <文件> [read块KB=64] [轮数=5] [--cold] [--group=read|mmap|both]
 *
 *   默认(热缓存): 先静默预热 1 轮让文件进 page cache, 再测 N 轮 -> 对比 CPU 拷贝开销
 *   --cold(冷缓存): 不预热, 第 1 轮标"冷缓存"(运行前需 sudo 清 page cache),
 *                   第 2..N 轮标"热缓存" -> 对比真实磁盘读速度
 *   --group=read|mmap : 只跑某一组(冷缓存模式下建议分组各清一次缓存分别跑,
 *                        否则第二组的"第1轮"会被第一组预热成热缓存)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>      /* open, O_RDONLY ...... 第2章 */
#include <unistd.h>     /* read, close, fstat ... 第2章 */
#include <sys/stat.h>   /* struct stat, stat/fstat . 第5章 */
#include <sys/mman.h>   /* mmap, munmap, madvise  第13章 13.5 */
#include <sys/time.h>   /* gettimeofday .......... 第7章 7.2 */
#include <errno.h>      /* errno ................. 第3章 3.2 */

/* 全局 sink：防止编译器把"读数据"优化掉，保证 mmap 真的触发缺页读入 */
volatile unsigned char g_sink = 0;

/* 取当前微秒时间戳 (第7章 7.2.3 gettimeofday) */
static double now_us(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec * 1e6 + (double)tv.tv_usec;
}

/* 取文件大小 (第5章 5.2 stat) */
static long long file_size(const char *path) {
    struct stat st;
    if (stat(path, &st) < 0) { perror("stat"); return -1; }  /* 第3章 3.2 perror */
    return (long long)st.st_size;
}

/* ---------- read 组：普通 I/O (第2章) ----------
 * open -> 循环 read 到 EOF -> close；数据拷进用户态 buffer
 */
static int bench_read(const char *path, size_t block, int rounds) {
    void *buf = malloc(block);           /* 第7章 7.6 malloc */
    if (!buf) { perror("malloc"); return -1; }
    for (int r = 0; r < rounds; r++) {
        int fd = open(path, O_RDONLY);   /* 第2章 2.3 open */
        if (fd < 0) { perror("open"); free(buf); return -1; }
        ssize_t n;
        while ((n = read(fd, buf, block)) > 0) {  /* 第2章 2.5 read */
            g_sink ^= ((unsigned char *)buf)[0];  /* 消费数据，防优化 */
        }
        if (n < 0) perror("read");
        close(fd);                         /* 第2章 2.6 close */
    }
    free(buf);                            /* 第7章 7.6 free */
    return 0;
}

/* ---------- mmap 组：存储映射 I/O (第13章 13.5) ----------
 * open -> fstat 取大小 -> mmap 映射 -> 访问数据触发读页 -> munmap -> close
 * 无用户态 buffer 拷贝，文件页直接映射进用户地址空间
 */
static int bench_mmap(const char *path, int rounds) {
    for (int r = 0; r < rounds; r++) {
        int fd = open(path, O_RDONLY);
        if (fd < 0) { perror("open"); return -1; }
        struct stat st;
        if (fstat(fd, &st) < 0) { perror("fstat"); close(fd); return -1; }  /* 第5章 5.3 */
        size_t len = (size_t)st.st_size;
        /* 第13章 13.5.1 mmap: PROT_READ 只读, MAP_PRIVATE 私有映射 */
        char *p = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p == MAP_FAILED) { perror("mmap"); close(fd); return -1; }
        madvise(p, len, MADV_SEQUENTIAL); /* 13.5 配套: 提示顺序读, 提前预读 */
        /* 每页访问一个字节 -> 触发缺页中断, 把文件页真正读入内存 */
        for (size_t i = 0; i < len; i += 4096) g_sink ^= p[i];
        munmap(p, len);                   /* 第13章 13.5.1 munmap 解除映射 */
        close(fd);
    }
    return 0;
}

#define MIB (1024.0*1024.0)

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
            "用法: %s <文件> [read块KB=64] [轮数=5] [--cold] [--group=read|mmap|both]\n",
            argv[0]);
        return 1;
    }

    const char *path = NULL;
    size_t block = 64 * 1024;
    int   rounds = 5;
    int   cold = 0;
    int   do_read = 1, do_mmap = 1;

    /* 解析参数：位置参数 <文件> [块KB] [轮数] + 可选 --cold / --group= */
    int positional = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--cold") == 0) { cold = 1; continue; }
        if (strncmp(argv[i], "--group=", 8) == 0) {
            const char *g = argv[i] + 8;
            if      (strcmp(g, "read") == 0) { do_read = 1; do_mmap = 0; }
            else if (strcmp(g, "mmap") == 0) { do_read = 0; do_mmap = 1; }
            else if (strcmp(g, "both") == 0) { do_read = 1; do_mmap = 1; }
            else { fprintf(stderr, "未知 --group=%s (read|mmap|both)\n", g); return 1; }
            continue;
        }
        if (positional == 0)      path = argv[i];
        else if (positional == 1) block = (size_t)atol(argv[i]) * 1024;
        else if (positional == 2) rounds = atoi(argv[i]);
        positional++;
    }
    if (!path) { fprintf(stderr, "缺少文件参数\n"); return 1; }
    if (block == 0) block = 64 * 1024;
    if (rounds < 1) rounds = 5;

    long long sz = file_size(path);
    if (sz <= 0) return 1;

    printf("文件: %s\n", path);
    printf("大小: %lld 字节 (%.2f MiB)\n", sz, sz / MIB);
    printf("模式: %s\n",
           cold ? "冷缓存 (--cold: 不预热, 第1轮=冷, 运行前需 sudo 清 page cache)"
                : "热缓存 (默认: 先预热 1 轮, 对比 CPU 拷贝开销)");
    printf("read 块: %.0f KiB | 轮数: %d | 分组: %s\n\n",
           block / 1024.0, rounds,
           (do_read && do_mmap) ? "read + mmap" : (do_read ? "仅 read" : "仅 mmap"));

    double t0, t1;
    double read_avg = 0, mmap_avg = 0;

    if (!cold) {
        /* 预热 1 轮: 让文件进入 page cache, 保证两组都从内存读, 公平对比 CPU 开销 */
        printf("[预热] 先各读 1 轮使 page cache 变热...\n\n");
        if (do_read) bench_read(path, block, 1);
        if (do_mmap) bench_mmap(path, 1);
    } else {
        printf("[冷缓存模式] 未预热: 第 1 轮为冷缓存读数(请确保运行前已清 page cache),\n"
               "               第 2 轮起为热缓存读数.\n\n");
    }

    /* read 组 */
    if (do_read) {
        double read_sum = 0;
        printf("===== read 组 (普通 I/O, 第2章) =====\n");
        for (int r = 0; r < rounds; r++) {
            const char *tag = (cold && r == 0) ? "[冷]" : "[热]";
            t0 = now_us();
            if (bench_read(path, block, 1) < 0) return 1;
            t1 = now_us();
            double dt = t1 - t0;
            double mbps = (sz / MIB) / (dt / 1e6);
            printf("  第%d轮 %s: %8.1f us  =>  %8.0f MiB/s\n", r + 1, tag, dt, mbps);
            read_sum += dt;
        }
        read_avg = read_sum / rounds;
        printf("  平均 : %8.1f us  =>  %8.0f MiB/s\n\n",
               read_avg, (sz / MIB) / (read_avg / 1e6));
    }

    /* mmap 组 */
    if (do_mmap) {
        double mmap_sum = 0;
        printf("===== mmap 组 (存储映射 I/O, 第13章 13.5) =====\n");
        for (int r = 0; r < rounds; r++) {
            const char *tag = (cold && r == 0) ? "[冷]" : "[热]";
            t0 = now_us();
            if (bench_mmap(path, 1) < 0) return 1;
            t1 = now_us();
            double dt = t1 - t0;
            double mbps = (sz / MIB) / (dt / 1e6);
            printf("  第%d轮 %s: %8.1f us  =>  %8.0f MiB/s\n", r + 1, tag, dt, mbps);
            mmap_sum += dt;
        }
        mmap_avg = mmap_sum / rounds;
        printf("  平均 : %8.1f us  =>  %8.0f MiB/s\n\n",
               mmap_avg, (sz / MIB) / (mmap_avg / 1e6));
    }

    printf("===== 对比 =====\n");
    if (do_read)
        printf("read 平均: %.1f us  =>  %.0f MiB/s\n",
               read_avg, (sz / MIB) / (read_avg / 1e6));
    if (do_mmap)
        printf("mmap 平均: %.1f us  =>  %.0f MiB/s\n",
               mmap_avg, (sz / MIB) / (mmap_avg / 1e6));
    if (do_read && do_mmap)
        printf("mmap 相对 read 加速比: %.2fx\n", read_avg / mmap_avg);
    printf("(g_sink=%d, 防止优化校验)\n", g_sink);
    return 0;
}
