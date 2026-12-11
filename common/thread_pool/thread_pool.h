#ifndef THREAD_POOL_H
#define THREAD_POOL_H

typedef void (*task_fn)(void *arg);

typedef struct thread_pool thread_pool;

thread_pool *tp_create(int nthreads);
int  tp_submit(thread_pool *tp, task_fn fn, void *arg); /* 0 ok, -1 shutdown */
void tp_shutdown(thread_pool *tp);                      /* 等队列清空再销毁 */
int  tp_pending(thread_pool *tp);                       /* 队列待处理任务数 */

#endif
