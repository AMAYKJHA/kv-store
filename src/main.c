#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rkv/net_server.h"
#include "rkv/util_log.h"

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    int port = 6379;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 && i + 1 < argc) {
            host = argv[++i];
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else {
            fprintf(stderr, "usage: %s [-h host] [-p port]\n", argv[0]);
            return 1;
        }
    }

    server_t srv;
    if (rkv_server_init(&srv, host, port) != 0) {
        fprintf(stderr, "server init failed\n");
        return 1;
    }

    rkv_log(RKV_LOG_INFO, "rkv-server starting on %s:%d", host, port);
    rkv_server_run(&srv); // blocks until SIGINT/SIGTERM
    rkv_server_shutdown(&srv);

    return 0;
}
