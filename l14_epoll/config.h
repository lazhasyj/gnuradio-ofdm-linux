#ifndef L14_CONFIG_H
#define L14_CONFIG_H

typedef struct {
    int    port;
    int    workers;
    char   io[16];        /* select / poll / epoll */
    int    log_level;     /* 0-4, 见 logger.h */
    char   log_file[256];
    char   data[256];
    char   tx[256];
    int    max_conn;
} config_t;

void config_defaults(config_t *c);
int  config_load(config_t *c, const char *path);  /* 0 ok, -1 打不开 */

#endif
