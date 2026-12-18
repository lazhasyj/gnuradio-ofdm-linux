#ifndef L14_SERVER_H
#define L14_SERVER_H

#include <pthread.h>
#include <time.h>
#include "thread_pool.h"

typedef struct {
    pthread_mutex_t lock;
    volatile int running;
    int    workers;
    char   io_mode[16];
    long   blocks, bytes, bits, err;
    double ber;
    int    npkts, stride, phase;
    double tput;
    struct timespec tp_last;
    long   tp_last_blocks;
} stats_t;

extern stats_t        g_stats;
extern thread_pool   *g_tp;
extern volatile int   g_shutdown;
extern int            g_self_pipe[2];

void server_notify(void);  /* 写 self-pipe 唤醒事件循环 (worker 完成后调用) */

#endif
