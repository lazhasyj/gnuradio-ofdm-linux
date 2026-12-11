#include "thread_pool.h"
#include <pthread.h>
#include <stdlib.h>

typedef struct task_node {
    task_fn fn;
    void *arg;
    struct task_node *next;
} task_node;

struct thread_pool {
    pthread_t *threads;
    int nthreads;
    task_node *head, *tail;
    int count;
    int shutdown;
    pthread_mutex_t lock;
    pthread_cond_t cond;
};

static void *worker(void *arg) {
    thread_pool *tp = (thread_pool *)arg;
    for (;;) {
        pthread_mutex_lock(&tp->lock);
        while (tp->count == 0 && !tp->shutdown)
            pthread_cond_wait(&tp->cond, &tp->lock);
        if (tp->count == 0 && tp->shutdown) {
            pthread_mutex_unlock(&tp->lock);
            break;
        }
        task_node *node = tp->head;
        tp->head = node->next;
        if (tp->head == NULL) tp->tail = NULL;
        tp->count--;
        pthread_mutex_unlock(&tp->lock);
        node->fn(node->arg);
        free(node);
    }
    return NULL;
}

thread_pool *tp_create(int nthreads) {
    if (nthreads < 1) nthreads = 1;
    thread_pool *tp = calloc(1, sizeof(*tp));
    tp->threads = calloc(nthreads, sizeof(pthread_t));
    tp->nthreads = nthreads;
    pthread_mutex_init(&tp->lock, NULL);
    pthread_cond_init(&tp->cond, NULL);
    for (int i = 0; i < nthreads; i++)
        pthread_create(&tp->threads[i], NULL, worker, tp);
    return tp;
}

int tp_submit(thread_pool *tp, task_fn fn, void *arg) {
    task_node *node = malloc(sizeof(*node));
    if (!node) return -1;
    node->fn = fn; node->arg = arg; node->next = NULL;
    pthread_mutex_lock(&tp->lock);
    if (tp->shutdown) { pthread_mutex_unlock(&tp->lock); free(node); return -1; }
    if (tp->tail) tp->tail->next = node; else tp->head = node;
    tp->tail = node;
    tp->count++;
    pthread_cond_signal(&tp->cond);
    pthread_mutex_unlock(&tp->lock);
    return 0;
}

void tp_shutdown(thread_pool *tp) {
    pthread_mutex_lock(&tp->lock);
    tp->shutdown = 1;
    pthread_cond_broadcast(&tp->cond);
    pthread_mutex_unlock(&tp->lock);
    for (int i = 0; i < tp->nthreads; i++)
        pthread_join(tp->threads[i], NULL);
    task_node *p = tp->head;
    while (p) { task_node *n = p->next; free(p); p = n; }
    pthread_mutex_destroy(&tp->lock);
    pthread_cond_destroy(&tp->cond);
    free(tp->threads);
    free(tp);
}

int tp_pending(thread_pool *tp) {
    pthread_mutex_lock(&tp->lock);
    int c = tp->count;
    pthread_mutex_unlock(&tp->lock);
    return c;
}
