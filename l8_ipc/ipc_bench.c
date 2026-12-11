#define _GNU_SOURCE
/*
 * ipc_bench.c — Level 8
 * fork 双进程: 父(生产者)读文件分块经 IPC 发给子(消费者).
 * 支持 5 种 IPC: pipe | fifo | shm | msgq | sem
 *   pipe  : 匿名管道
 *   fifo  : 命名管道 mkfifo
 *   shm   : 共享内存 mmap + POSIX 信号量(sem_t, pshared) 同步
 *   msgq  : System V 消息队列 msgget/msgsnd/msgrcv (单条上限 msgmax)
 *   sem   : 共享内存 + System V 信号量(semget/semop) 同步
 *          对比同一条零拷贝数据通道下 POSIX sem 与 System V sem 的延迟差异
 *
 * 消费者: 重组 rx 字节流 → FNV 校验每块完整性 → (可选) compute_ber 验证 BER 与基线一致.
 * 单向延迟: 包头携带发送时间戳, 同机 gettimeofday 同步, 延迟真实有效.
 *
 * 用法:
 *   ./ipc_bench --ipc pipe  --file data/signal.dat  [--chunk 65536]
 *   ./ipc_bench --ipc fifo  --file data/ber_rx.dat --chunk 65536 --verify-ber data/ber_tx.dat
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <sys/mman.h>
#include <semaphore.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>

#include "ber.h"

#define MAGIC          0x4C384950u   /* "L8IP" */
#define DEFAULT_CHUNK  (64 * 1024)
#define MSG_TEXT_MAX   8192          /* msgmax 上限 */

typedef struct {
    uint32_t magic;
    uint32_t index;
    uint32_t length;
    uint32_t cksum;             /* FNV-1a 32-bit of payload */
    uint32_t send_sec;
    uint32_t send_usec;
    uint32_t reserved;
} pkt_hdr_t;                    /* 28 bytes */

/* 共享内存单槽: 包头 + 载荷 */
typedef struct {
    pkt_hdr_t hdr;
    uint8_t   data[];
} shm_slot_t;

/* System V 消息 */
typedef struct {
    long      mtype;
    pkt_hdr_t hdr;
    uint8_t   data[MSG_TEXT_MAX - sizeof(pkt_hdr_t)];   /* 8164 */
} msg_t;

/* -------------------- 全局 IPC 状态 -------------------- */
static struct {
    const char *name;
    int         fd_rd, fd_wr;          /* pipe/fifo */
    char        fifo_path[128];        /* fifo */
    uint8_t    *shm_base;              /* shm/sem */
    size_t      shm_size;
    shm_slot_t *slot;                  /* shm/sem 数据槽 */
    sem_t      *sem_prod, *sem_cons;   /* shm: POSIX sem */
    int         semid;                 /* sem: System V sem set */
    int         msgqid;                /* msgq */
} G;

static size_t  G_chunk;
static size_t  G_fsize;
static uint8_t *G_filebuf;   /* 父进程: 整个文件 */

/* -------------------- 工具函数 -------------------- */
static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static long long now_usec(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000000LL + (long long)tv.tv_usec;
}

static void die(const char *s) { perror(s); exit(1); }

static ssize_t read_all(int fd, void *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (uint8_t *)buf + got, n - got);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) break;
        got += (size_t)r;
    }
    return (ssize_t)got;
}

static ssize_t write_all(int fd, const void *buf, size_t n)
{
    size_t put = 0;
    while (put < n) {
        ssize_t w = write(fd, (const uint8_t *)buf + put, n - put);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        put += (size_t)w;
    }
    return (ssize_t)put;
}

static void P(int semid, int s) { struct sembuf sb = {(unsigned short)s, -1, 0}; semop(semid, &sb, 1); }
static void V(int semid, int s) { struct sembuf sb = {(unsigned short)s, +1, 0}; semop(semid, &sb, 1); }

/* -------------------- IPC: 建立(fork 前) -------------------- */
static void ipc_setup(const char *ipc)
{
    memset(&G, 0, sizeof(G));
    G.name = ipc;

    if (!strcmp(ipc, "pipe")) {
        int pfd[2];
        if (pipe(pfd) < 0) die("pipe");
        G.fd_rd = pfd[0]; G.fd_wr = pfd[1];
    }
    else if (!strcmp(ipc, "fifo")) {
        snprintf(G.fifo_path, sizeof(G.fifo_path), "/tmp/l8_fifo_%d", (int)getpid());
        unlink(G.fifo_path);
        if (mkfifo(G.fifo_path, 0666) < 0) die("mkfifo");
    }
    else if (!strcmp(ipc, "shm")) {
        G.shm_size = 2 * sizeof(sem_t) + sizeof(shm_slot_t) + G_chunk;
        G.shm_base = (uint8_t *)mmap(NULL, G.shm_size, PROT_READ | PROT_WRITE,
                                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (G.shm_base == MAP_FAILED) die("mmap shm");
        G.sem_prod = (sem_t *)G.shm_base;
        G.sem_cons = (sem_t *)(G.shm_base + sizeof(sem_t));
        G.slot     = (shm_slot_t *)(G.shm_base + 2 * sizeof(sem_t));
        if (sem_init(G.sem_prod, 1, 1) < 0) die("sem_init prod");   /* pshared=1 */
        if (sem_init(G.sem_cons, 1, 0) < 0) die("sem_init cons");
    }
    else if (!strcmp(ipc, "sem")) {
        G.shm_size = sizeof(shm_slot_t) + G_chunk;
        G.shm_base = (uint8_t *)mmap(NULL, G.shm_size, PROT_READ | PROT_WRITE,
                                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (G.shm_base == MAP_FAILED) die("mmap sem-shm");
        G.slot = (shm_slot_t *)G.shm_base;
        G.semid = semget(IPC_PRIVATE, 2, IPC_CREAT | 0666);
        if (G.semid < 0) die("semget");
        if (semctl(G.semid, 0, SETVAL, 1) < 0) die("semctl set prod");  /* [0]=prod=1 */
        if (semctl(G.semid, 1, SETVAL, 0) < 0) die("semctl set cons");  /* [1]=cons=0 */
    }
    else if (!strcmp(ipc, "msgq")) {
        G.msgqid = msgget(IPC_PRIVATE, IPC_CREAT | 0666);
        if (G.msgqid < 0) die("msgget");
    }
    else {
        fprintf(stderr, "unknown ipc '%s'\n", ipc);
        exit(2);
    }
}

/* -------------------- IPC: 打开端点(fork 后) -------------------- */
static void ipc_producer_open(void)
{
    if (!strcmp(G.name, "fifo")) {
        G.fd_wr = open(G.fifo_path, O_WRONLY);
        if (G.fd_wr < 0) die("fifo open WR");
    }
}
static void ipc_consumer_open(void)
{
    if (!strcmp(G.name, "fifo")) {
        G.fd_rd = open(G.fifo_path, O_RDONLY);
        if (G.fd_rd < 0) die("fifo open RD");
    }
}

/* -------------------- IPC: 发送一块 -------------------- */
static void ipc_send_chunk(const pkt_hdr_t *hdr, const uint8_t *payload)
{
    uint32_t len = hdr->length;
    if (!strcmp(G.name, "pipe") || !strcmp(G.name, "fifo")) {
        if (write_all(G.fd_wr, hdr, sizeof(*hdr)) != (ssize_t)sizeof(*hdr)) die("write hdr");
        if (len && write_all(G.fd_wr, payload, len) != (ssize_t)len) die("write payload");
    }
    else if (!strcmp(G.name, "shm")) {
        sem_wait(G.sem_prod);
        G.slot->hdr = *hdr;
        if (len) memcpy(G.slot->data, payload, len);
        sem_post(G.sem_cons);
    }
    else if (!strcmp(G.name, "sem")) {
        P(G.semid, 0);
        G.slot->hdr = *hdr;
        if (len) memcpy(G.slot->data, payload, len);
        V(G.semid, 1);
    }
    else if (!strcmp(G.name, "msgq")) {
        msg_t m;
        m.mtype = 1;
        m.hdr = *hdr;
        if (len) memcpy(m.data, payload, len);
        if (msgsnd(G.msgqid, &m, sizeof(pkt_hdr_t) + len, 0) < 0) die("msgsnd");
    }
}

/* -------------------- IPC: 接收一块(返回载荷长度, 0=终止块) -------------------- */
static ssize_t ipc_recv_chunk(pkt_hdr_t *hdr, uint8_t *payload)
{
    if (!strcmp(G.name, "pipe") || !strcmp(G.name, "fifo")) {
        if (read_all(G.fd_rd, hdr, sizeof(*hdr)) != (ssize_t)sizeof(*hdr)) return -1;
        if (hdr->magic != MAGIC) return -1;
        if (hdr->length == 0) return 0;                 /* 终止块 */
        if (read_all(G.fd_rd, payload, hdr->length) != (ssize_t)hdr->length) return -1;
        return (ssize_t)hdr->length;
    }
    else if (!strcmp(G.name, "shm")) {
        sem_wait(G.sem_cons);
        *hdr = G.slot->hdr;
        ssize_t len = (ssize_t)hdr->length;
        if (len > 0) memcpy(payload, G.slot->data, (size_t)len);
        sem_post(G.sem_prod);
        return len;
    }
    else if (!strcmp(G.name, "sem")) {
        P(G.semid, 1);
        *hdr = G.slot->hdr;
        ssize_t len = (ssize_t)hdr->length;
        if (len > 0) memcpy(payload, G.slot->data, (size_t)len);
        V(G.semid, 0);
        return len;
    }
    else if (!strcmp(G.name, "msgq")) {
        msg_t m;
        ssize_t r = msgrcv(G.msgqid, &m, MSG_TEXT_MAX, 1, 0);
        if (r < 0) return -1;
        *hdr = m.hdr;
        ssize_t len = (ssize_t)hdr->length;
        if (len > 0) memcpy(payload, m.data, (size_t)len);
        return len;
    }
    return -1;
}

/* -------------------- IPC: 清理(父进程 waitpid 后) -------------------- */
static void ipc_cleanup(void)
{
    if (!strcmp(G.name, "fifo")) {
        if (G.fd_wr >= 0) close(G.fd_wr);
        unlink(G.fifo_path);
    }
    else if (!strcmp(G.name, "shm")) {
        sem_destroy(G.sem_prod);
        sem_destroy(G.sem_cons);
        if (G.shm_base) munmap(G.shm_base, G.shm_size);
    }
    else if (!strcmp(G.name, "sem")) {
        if (G.shm_base) munmap(G.shm_base, G.shm_size);
        if (G.semid >= 0) semctl(G.semid, 0, IPC_RMID);
    }
    else if (!strcmp(G.name, "msgq")) {
        if (G.msgqid >= 0) msgctl(G.msgqid, IPC_RMID, NULL);
    }
    else if (!strcmp(G.name, "pipe")) {
        if (G.fd_rd >= 0) close(G.fd_rd);
    }
}

/* -------------------- main -------------------- */
int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);

    const char *ipc       = "pipe";
    const char *fname     = "data/signal.dat";
    const char *ber_tx    = NULL;          /* 非 NULL 则消费者算 BER */
    size_t      chunk     = DEFAULT_CHUNK;

    for (int i = 1; i < argc; i++) {
        if      (!strcmp(argv[i], "--ipc")       && i + 1 < argc) ipc    = argv[++i];
        else if (!strcmp(argv[i], "--file")      && i + 1 < argc) fname  = argv[++i];
        else if (!strcmp(argv[i], "--chunk")     && i + 1 < argc) chunk  = (size_t)atol(argv[++i]);
        else if (!strcmp(argv[i], "--verify-ber")&& i + 1 < argc) ber_tx = argv[++i];
        else if (!strcmp(argv[i], "--help")) {
            printf("usage: %s --ipc pipe|fifo|shm|msgq|sem --file F [--chunk N] [--verify-ber TX]\n", argv[0]);
            return 0;
        }
    }

    /* msgq 单条上限: 载荷 ≤ 8192 - 28 = 8164 */
    if (!strcmp(ipc, "msgq") && chunk > MSG_TEXT_MAX - sizeof(pkt_hdr_t)) {
        fprintf(stderr, "[ipc_bench] msgq: chunk 限制为 %zu (msgmax)\n",
                (size_t)(MSG_TEXT_MAX - sizeof(pkt_hdr_t)));
        chunk = MSG_TEXT_MAX - sizeof(pkt_hdr_t);
    }
    G_chunk = chunk;

    /* 读整个文件进内存(父进程) */
    int fd = open(fname, O_RDONLY);
    if (fd < 0) die("open input");
    struct stat st;
    if (fstat(fd, &st) < 0) die("fstat");
    G_fsize = (size_t)st.st_size;
    G_filebuf = (uint8_t *)malloc(G_fsize ? G_fsize : 1);
    if (!G_filebuf) die("malloc");
    ssize_t got = read_all(fd, G_filebuf, G_fsize);
    close(fd);
    if (got != (ssize_t)G_fsize) { fprintf(stderr, "short read %zd/%zu\n", got, G_fsize); return 1; }

    size_t nchunks = (G_fsize + chunk - 1) / chunk;
    if (nchunks == 0) { fprintf(stderr, "empty file\n"); return 1; }

    printf("[ipc_bench] ipc=%s file=%s size=%zu chunk=%zu nchunks=%zu%s%s\n",
           ipc, fname, G_fsize, chunk, nchunks,
           ber_tx ? " verify_ber=" : "", ber_tx ? ber_tx : "");

    ipc_setup(ipc);

    pid_t pid = fork();
    if (pid < 0) die("fork");

    if (pid == 0) {
        /* ==================== 子进程: 消费者 ==================== */
        ipc_consumer_open();
        uint8_t *cbuf = (uint8_t *)malloc(chunk ? chunk : 1);
        uint8_t *reasm = (uint8_t *)malloc(G_fsize ? G_fsize : 1);
        if (!cbuf || !reasm) die("child malloc");

        uint32_t recv = 0, corrupt = 0;
        size_t   reasm_pos = 0;
        long long lat_min = 1000000000LL, lat_max = 0, lat_sum = 0;
        long long t_start = now_usec();

        while (1) {
            pkt_hdr_t hdr;
            ssize_t len = ipc_recv_chunk(&hdr, cbuf);
            long long recv_t = now_usec();   /* 纯 IPC 接收完成时刻: 不含后续校验/重组 */
            if (len < 0) { corrupt++; break; }
            if (len == 0) break;                          /* 终止块 */

            /* 延迟 = 纯 IPC 单向传输 (父打戳 → 子收到), 不含 FNV 校验与 memcpy 重组开销 */
            long long send_t = (long long)hdr.send_sec * 1000000LL + (long long)hdr.send_usec;
            long long lat = recv_t - send_t;
            if (lat < lat_min) lat_min = lat;
            if (lat > lat_max) lat_max = lat;
            lat_sum += lat;

            if (hdr.magic != MAGIC || hdr.index != recv) corrupt++;
            uint32_t ck = fnv1a(cbuf, (size_t)len);
            if (ck != hdr.cksum) corrupt++;

            if (reasm_pos + (size_t)len <= G_fsize) {
                memcpy(reasm + reasm_pos, cbuf, (size_t)len);
                reasm_pos += (size_t)len;
            }
            recv++;
        }
        long long t_end = now_usec();

        double secs = (double)(t_end - t_start) / 1e6;
        double mib  = (double)G_fsize / (1024.0 * 1024.0);
        double mbps = (secs > 0) ? mib / secs : 0.0;
        long long lat_avg = (recv > 0) ? lat_sum / (long long)recv : 0;
        printf("[child ] recv=%u corrupt=%u reasm=%zu/%zu time=%.3fs throughput=%.2f MiB/s "
               "lat(us) min=%lld avg=%lld max=%lld\n",
               recv, corrupt, reasm_pos, G_fsize, secs, mbps, lat_min, lat_avg, lat_max);

        /* BER 验证: 重组完整 rx → 算 BER, 应与基线一致 */
        if (ber_tx && reasm_pos == G_fsize) {
            ber_result_t bres;
            if (compute_ber(ber_tx, reasm, reasm_pos, &bres) == 0) {
                printf("[child ] BER: stride=%d phase=%d npkts=%d bits=%ld err=%ld BER=%.3e\n",
                       bres.stride, bres.phase, bres.npkts, bres.bits, bres.err, bres.ber);
            }
        } else if (ber_tx) {
            printf("[child ] BER: SKIP (reasm incomplete %zu/%zu)\n", reasm_pos, G_fsize);
        }

        free(cbuf); free(reasm);
        fflush(stdout);
        _exit(corrupt ? 1 : 0);
    }

    /* ==================== 父进程: 生产者 ==================== */
    ipc_producer_open();
    long long t_start = now_usec();

    for (size_t i = 0; i < nchunks; i++) {
        size_t off = i * chunk;
        size_t len = (off + chunk <= G_fsize) ? chunk : (G_fsize - off);

        pkt_hdr_t hdr;
        hdr.magic    = MAGIC;
        hdr.index    = (uint32_t)i;
        hdr.length   = (uint32_t)len;
        hdr.cksum    = fnv1a(G_filebuf + off, len);
        struct timeval tv;
        gettimeofday(&tv, NULL);
        hdr.send_sec  = (uint32_t)tv.tv_sec;
        hdr.send_usec = (uint32_t)tv.tv_usec;
        hdr.reserved  = 0;
        ipc_send_chunk(&hdr, G_filebuf + off);
    }
    /* 终止块: length=0 通知消费者结束 */
    pkt_hdr_t term;
    memset(&term, 0, sizeof(term));
    term.magic = MAGIC;
    term.index = (uint32_t)nchunks;
    term.length = 0;
    ipc_send_chunk(&term, NULL);

    if (!strcmp(ipc, "pipe") || !strcmp(ipc, "fifo")) {
        if (G.fd_wr >= 0) { close(G.fd_wr); G.fd_wr = -1; }
    }

    int status = 0;
    waitpid(pid, &status, 0);
    long long t_end = now_usec();

    double secs = (double)(t_end - t_start) / 1e6;
    double mib  = (double)G_fsize / (1024.0 * 1024.0);
    double mbps = (secs > 0) ? mib / secs : 0.0;
    int child_exit = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    printf("[parent] sent=%zu wall=%.3fs throughput=%.2f MiB/s child_exit=%d\n",
           nchunks, secs, mbps, child_exit);

    ipc_cleanup();
    free(G_filebuf);
    return (child_exit == 0) ? 0 : 1;
}
