#define _GNU_SOURCE
#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

void config_defaults(config_t *c) {
    c->port = 9100;
    c->workers = 4;
    strcpy(c->io, "epoll");
    c->log_level = 1;
    c->log_file[0] = '\0';
    strcpy(c->data, "../data/ber_rx_l8.dat");
    strcpy(c->tx, "../data/ber_tx_l8.dat");
    c->max_conn = 1024;
}

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)*(e - 1))) *--e = '\0';
    return s;
}

int config_load(config_t *c, const char *path) {
    if (!path || !path[0]) return 0;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = trim(line);
        if (!*p || *p == '#') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim(p);
        char *val = trim(eq + 1);
        if (strcmp(key, "port") == 0)            c->port = atoi(val);
        else if (strcmp(key, "workers") == 0)    c->workers = atoi(val);
        else if (strcmp(key, "io") == 0)       { strncpy(c->io, val, sizeof(c->io)-1); c->io[sizeof(c->io)-1]='\0'; }
        else if (strcmp(key, "log_level") == 0)  c->log_level = atoi(val);
        else if (strcmp(key, "log_file") == 0) { strncpy(c->log_file, val, sizeof(c->log_file)-1); c->log_file[sizeof(c->log_file)-1]='\0'; }
        else if (strcmp(key, "data") == 0)     { strncpy(c->data, val, sizeof(c->data)-1); c->data[sizeof(c->data)-1]='\0'; }
        else if (strcmp(key, "tx") == 0)       { strncpy(c->tx, val, sizeof(c->tx)-1); c->tx[sizeof(c->tx)-1]='\0'; }
        else if (strcmp(key, "max_conn") == 0)   c->max_conn = atoi(val);
    }
    fclose(f);
    return 0;
}
