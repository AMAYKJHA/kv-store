// system headers
#include <sys/epoll.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>

// project headers
#include "rkv/net_server.h"
#include "rkv/util_alloc.h"
#include "rkv/util_log.h"
#include "rkv/net_connection.h"
#include "rkv/resp.h"
#include "rkv/command.h"

//============================================================================================================
// create and initilize a new connection for this server using this clients fd
// called when accept() gives us a new client fd from file "socket.c"
// registers connection with epoll (watching for readability)
// first, we don't care about writability until we actually have a reply queued up
//============================================================================================================

void rkv_conn_create(server_t *srv, int fd) {
    conn *c = rkv_malloc(sizeof(conn));
    c->fd = fd;
    c->state = CONN_OPEN;
    rkv_buf_init(&c->in);
    rkv_buf_init(&c->out);
    c->out_sent = 0;
    c->want_write = false;
    c->close_after_write = false;

    // add connection to linked list of connections in server
    c->next = srv->conns;
    srv->conns = c;

    // register the client with epoll, watching for readability (EPOLLIN)
    if (rkv_epoll_add(srv->epoll_fd, fd, EPOLLIN, c) < 0) {
        
        rkv_log(RKV_LOG_ERROR, "epoll_add failed for fd %d: %s", fd, strerror(errno));
        rkv_conn_close(srv, c);
        return;
    }

    rkv_log(RKV_LOG_INFO, "accepted connection fd=%d", fd);
}

/* Consume every complete frame in c->in, dispatch it, and queue replies in
   c->out. A protocol error queues an error reply and closes after flush. A
   client that keeps pipelining while not reading its replies would grow c->out
   without bound; once it passes MAX_OUTPUT_BUF we drop the connection outright
   (we do not try to flush, since it is not reading). Returns 1 if the
   connection was closed and freed (the caller must not touch c). */
static int process_input(server_t *srv, conn *c) {
    for (;;) {
        resp_request req;
        size_t consumed = 0;
        resp_status st = resp_parse(c->in.data, c->in.len, &req, &consumed);

        if (st == RESP_NEED_MORE) {
            break;
        }
        if (st == RESP_PROTOCOL_ERROR) {
            resp_write_error(&c->out, "ERR Protocol error");
            c->close_after_write = true;
            rkv_buf_consume(&c->in, c->in.len);
            break;
        }

        int close = rkv_command_exec(srv->db, &req, &c->out);
        rkv_buf_consume(&c->in, consumed);
        if (close) {
            c->close_after_write = true;
            break;
        }
        if (c->out.len - c->out_sent > RKV_MAX_OUTPUT_BUF) {
            rkv_log(RKV_LOG_ERROR, "fd=%d exceeded MAX_OUTPUT_BUF, closing", c->fd);
            rkv_conn_close(srv, c);
            return 1;
        }
    }
    return 0;
}

//============================================================================================================
// it says "socket belonging to this connection is readable" - read as much as we can into c->in
// if we have a complete request, process it and queue up a reply in c->out
//============================================================================================================

void rkv_conn_on_readable(server_t *srv, conn *c) {
    char tmp[4096];

    for (;;) {
        ssize_t n = read(c->fd, tmp, sizeof(tmp));
        // RKV_MAX_INPUT_BUF : 34 MiB (Mebibyte) - maximum input buffer size
        // data received
        if (n > 0) {
            if (c->in.len + (size_t)n > RKV_MAX_INPUT_BUF) {
                rkv_log(RKV_LOG_ERROR, "fd=%d exceeded MAX_INPUT_BUF, closing", c->fd);
                rkv_conn_close(srv, c);
                return;
            }
            if (rkv_buf_append(&c->in, tmp, (size_t)n,RKV_MAX_INPUT_BUF) < 0) 
            {
                rkv_log(RKV_LOG_ERROR, "failed to append input for fd=%d", c->fd);
                rkv_conn_close(srv, c);
                return;
            }
            continue;
        }

        // client closed connection (EOF). Under level-triggered epoll a
        // peer-closed fd stays readable forever, so we MUST act on EOF now:
        // if there are unsent bytes, flush them then close; otherwise close
        // immediately. Leaving the conn open would busy-spin the loop and
        // leak the fd until shutdown.
        if (n == 0) {
            if (c->out.len > c->out_sent) {
                c->close_after_write = true;
                break;
            }
            rkv_conn_close(srv, c);
            return;
        }

        // n < 0 : error occurred while reading
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        if (errno == EINTR) continue;
        rkv_log(RKV_LOG_ERROR, "read() failed on fd=%d: %s", c->fd, strerror(errno));
        rkv_conn_close(srv, c);
        return;
    }


    if (process_input(srv, c)) {
        return; // connection was closed (output limit exceeded)
    }

    // arm EPOLLOUT only while there is something to send
    if (c->out.len > c->out_sent && !c->want_write) {
        c->want_write = true;
        rkv_epoll_mod(srv->epoll_fd, c->fd, EPOLLIN | EPOLLOUT, c);
    }
}

//============================================================================================================
// Write as much of c->out as the socket will currently accept
// We loop until either everything is sent or the kernel says "can't take more right now" (EAGAIN).
//============================================================================================================

void rkv_conn_on_writable(server_t *srv, conn *c) {
    while (c->out_sent < c->out.len) {
        ssize_t n = write(c->fd, c->out.data + c->out_sent, c->out.len - c->out_sent);

        if (n > 0) {
            c->out_sent += (size_t)n;
            continue;
        }
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break; // try again later 
            if (errno == EINTR) continue;
            rkv_log(RKV_LOG_ERROR, "write() failed on fd=%d: %s", c->fd, strerror(errno));
            rkv_conn_close(srv, c);
            return;
        }
    }

    if (c->out_sent == c->out.len) {
        // fully drained - reset the buffer and disarm EPOLLOUT
        // only enable EPOLLOUT when we actually have outgoing data
        c->out.len = 0;
        c->out_sent = 0;
        if (c->want_write) {
            c->want_write = false;
            rkv_epoll_mod(srv->epoll_fd, c->fd, EPOLLIN, c);
        }
        if (c->close_after_write) {
            rkv_conn_close(srv, c);
        }
    }
}

// cleanup function for a connection - called when the connection is closed or an error occurs
void rkv_conn_close(server_t *srv, conn *c) {
    // unlink from srv->conns (singly linked list removal) 
    conn **cur = &srv->conns;
    while (*cur) {
        if (*cur == c) { *cur = c->next; break; }
        cur = &(*cur)->next;
    }

    rkv_epoll_del(srv->epoll_fd, c->fd);
    close(c->fd);
    rkv_buf_free(&c->in);
    rkv_buf_free(&c->out);
    rkv_log(RKV_LOG_INFO, "closed connection fd=%d", c->fd);
    rkv_free(c);
}