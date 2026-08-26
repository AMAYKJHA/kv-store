
#include <stdio.h>
#include "rkv/net_server.h"
#include "rkv/util_log.h"

int main(void) {
    server_t srv;

    if (rkv_server_init(&srv, "127.0.0.1", 6379) != 0) {
        fprintf(stderr, "server init failed\n");
        return 1;
    }

    rkv_log(RKV_LOG_INFO, "rkv-server starting on 127.0.0.1:6379");
    rkv_server_run(&srv);       // blocks here until SIGINT/SIGTERM 
    rkv_server_shutdown(&srv);

    return 0;
}