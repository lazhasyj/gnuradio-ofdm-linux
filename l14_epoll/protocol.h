#ifndef L14_PROTOCOL_H
#define L14_PROTOCOL_H

typedef struct server_ctx server_ctx_t;

/* 处理一行命令, 把响应写到 fd. 返回 1 保持连接, 0 关闭 (QUIT) */
int protocol_handle(server_ctx_t *ctx, int fd, const char *line);

#endif
