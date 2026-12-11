/* 线程池单测: 4 线程并发提交 10 万个递增任务, 验证无丢失/无竞态 */
#include "thread_pool.h"
#include <stdio.h>

static long counter = 0;
static void inc(void *arg) { (void)arg; __sync_add_and_fetch(&counter, 1); }

int main(void) {
    thread_pool *tp = tp_create(4);
    const long N = 100000;
    for (long i = 0; i < N; i++) tp_submit(tp, inc, NULL);
    tp_shutdown(tp);
    int ok = (counter == N);
    printf("counter=%ld expected=%ld %s\n", counter, N, ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
