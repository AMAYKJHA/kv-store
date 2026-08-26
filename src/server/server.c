#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <signal.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>

#include "rkv/net_server.h"
#include "rkv/util_clock.h"
#include "rkv/util_log.h"

//================================================================================================================
// Register SIGINT/SIGTERM to arrive as a normal readable fd instead of an async signal handler
//================================================================================================================

static int setup_signalfd(void) {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);

    // blocking normal signal delivery (through signal-handler mechanism)
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) return -1;

    // instead receive them through signalfd
    return signalfd(-1, &mask, SFD_NONBLOCK);
}

//================================================================================================================
// initializes the entire server
//================================================================================================================

int rkv_server_init(server_t *srv, const char *bind_addr, int port) {
    memset(srv, 0, sizeof(*srv));

    // ignore signal pipe
    // SIGPIPE would otherwise kill the whole process if we write() to a socket the client already closed. 
    signal(SIGPIPE, SIG_IGN);

    // create listening socket
    srv->listen_fd = rkv_listen_socket_create(bind_addr, port);
    if (srv->listen_fd < 0) return -1;

    // create epoll instance
    srv->epoll_fd = epoll_create1(0);
    if (srv->epoll_fd < 0) {
        rkv_log(RKV_LOG_ERROR, "epoll_create1 failed: %s", strerror(errno));
        return -1;
    }

    // setup signalfd to handle SIGINT/SIGTERM
    srv->signal_fd = setup_signalfd();
    if (srv->signal_fd < 0) {
        rkv_log(RKV_LOG_ERROR,"signalfd setup failed: %s", strerror(errno));
        return -1;
    }

    if (rkv_epoll_add_fd(srv->epoll_fd, srv->listen_fd, EPOLLIN) < 0) return -1;
    if (rkv_epoll_add_fd(srv->epoll_fd, srv->signal_fd, EPOLLIN) < 0) return -1;

    srv->conns = NULL;
    srv->db = store_create();
    srv->shutdown_requested = false;
    srv->next_cron_at_ms = rkv_now_ms() + RKV_CRON_INTERVAL_MS;

    return 0;
}
//================================================================================================================
// periodic cron job for the server
//================================================================================================================

static void run_cron_if_due(server_t *srv) {
    long long now = rkv_now_ms();
    if (now < srv->next_cron_at_ms) return;

    store_active_expire(srv->db);
    srv->next_cron_at_ms = now + RKV_CRON_INTERVAL_MS;
}

//================================================================================================================
// actual event loop
//================================================================================================================

int rkv_server_run(server_t *srv) {
    struct epoll_event events[RKV_MAX_EVENTS];

    while (!srv->shutdown_requested) {
        long long now = rkv_now_ms();
        int timeout_ms = (int)(srv->next_cron_at_ms - now);
        if (timeout_ms < 0) timeout_ms = 0;

        int n = epoll_wait(srv->epoll_fd, events, RKV_MAX_EVENTS, timeout_ms);

        if (n < 0) {
            if (errno == EINTR) continue;
            rkv_log(RKV_LOG_ERROR, "epoll_wait failed: %s", strerror(errno));
            break;
        }

        for (int i = 0; i < n; i++) {

            
            // ev contains event flags
            uint32_t ev = events[i].events;

            if (events[i].data.fd == srv->listen_fd) {
                rkv_accept_all(srv);
                continue;
            }

            if (events[i].data.fd == srv->signal_fd) {
                struct signalfd_siginfo info;
                read(srv->signal_fd, &info, sizeof(info));
                rkv_log(RKV_LOG_INFO, "received shutdown signal");
                srv->shutdown_requested = true;
                continue;
            }
            void *ptr = events[i].data.ptr;
            conn *c = (conn *)ptr;

            if (ev & (EPOLLERR | EPOLLHUP)) {
                rkv_conn_close(srv, c);
                continue;
            }
            if (ev & EPOLLIN) {
                rkv_conn_on_readable(srv, c);
            }
            // ev & EPOLLOUT indicates the socket is ready for writing
            if (ev & EPOLLOUT) {
                rkv_conn_on_writable(srv, c);
            }
        }

        run_cron_if_due(srv);
    }

    return 0;
}

void rkv_server_shutdown(server_t *srv) {
    // close every live connection
    while (srv->conns) {
        rkv_conn_close(srv, srv->conns); // unlinks itself from the list
    }

    store_free(srv->db);
    close(srv->listen_fd);
    close(srv->signal_fd);
    close(srv->epoll_fd);
    rkv_log(RKV_LOG_INFO, "server shut down cleanly");
}