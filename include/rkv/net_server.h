// include guards
// (if not defined) only include this header if it hasnt already been included
#ifndef RKV_NET_SERVER_H
#define RKV_NET_SERVER_H

#include <stddef.h>
#include <stdbool.h>
#include "util_buf.h"

// server limits and constants
#define RKV_MAX_INPUT_BUF   (34u * 1024 * 1024)   // 34 MiB (Mebibyte)
#define RKV_MAX_OUTPUT_BUF  (64u * 1024 * 1024)   // 64 MiB 
#define RKV_MAX_EVENTS      256                    // epoll_wait batch size
#define RKV_CRON_INTERVAL_MS 100                   // every 100 ms server gets an opportunity to perform periodic maintenance 
// cron is time scheduler

// a connection's lifecycle: OPEN while normal, CLOSING once we're
// just waiting to flush the last bytes before shutting the fd. 

typedef enum { 
    CONN_OPEN, 
    CONN_CLOSING 
} conn_state;

// represents one connected client
typedef struct conn {
    int fd;
    conn_state state;

    rkv_buf in;              // raw bytes read from the socket 
    rkv_buf out;             // bytes waiting to be written out 
    size_t out_sent;         // how much of out we've already written 

    bool want_write;          // connection currently wants to write (EPOLLOUT) - set when out has data, cleared when out is empty
    bool close_after_write;   // true for QUIT / fatal errors: flush then close

    struct conn *next;        // intrusive linked list(each connection points another)
} conn;

// whole server state
typedef struct {
    int listen_fd;
    int epoll_fd;
    int signal_fd;
    conn *conns;               // pointer to the first connection in linked list
    bool shutdown_requested;    // true if shutdown requested else keep running
    long long next_cron_at_ms;  //next time to run cron tasks 
} server_t;

// Lifecycle functions main.c will call
// function declarations

//intialize or start preparing for the server
int  rkv_server_init(server_t *srv, const char *bind_addr, int port);
// run the server, blocks until shutdown requested
int  rkv_server_run(server_t *srv);     
// shutdown the server, close all connections, free memory
void rkv_server_shutdown(server_t *srv);

#endif