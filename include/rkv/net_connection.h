#ifndef RKV_NET_CONNECTION_H
#define RKV_NET_CONNECTION_H

#include "rkv/net_server.h"

void rkv_conn_create(server_t *srv, int fd);
void rkv_conn_on_readable(server_t *srv, conn *c);
void rkv_conn_on_writable(server_t *srv, conn *c);
void rkv_conn_close(server_t *srv, conn *c);

#endif // RKV_NET_CONNECTION_H