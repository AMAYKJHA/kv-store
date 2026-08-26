#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/epoll.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>

#include "rkv/net_server.h"
#include "rkv/util_log.h"

// make a socket(fd) non-blocking
static int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
//============================================================================================================
// creating the listening socket
// binding it to the specified address and port
// and setting it to listen for incoming connections. 
//============================================================================================================

int rkv_listen_socket_create(const char *bind_addr, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        rkv_log(RKV_LOG_ERROR, "socket() failed: %s", strerror(errno));
        return -1;
    }

    // SO_REUSEADDR: allow the server to reuse the address/port more conveniently after restart

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;

    // convert host byte order(little-endian) to network byte order (big-endian) for the port number
    addr.sin_port = htons((unsigned short)port);

    // converts human-readable ip address into binary form that the socket API can use
    if (inet_pton(AF_INET, bind_addr, &addr.sin_addr) != 1) {
        rkv_log(RKV_LOG_ERROR, "invalid bind address: %s", bind_addr);
        close(fd);
        return -1;
    }

    //attach this socket to a particular ip address and port
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        rkv_log(RKV_LOG_ERROR, "bind() failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    // start listening for incoming connections on this socket
    // SOMAXCONN is a constant that specifies the maximum number of pending connections that can be queued up 
    if (listen(fd, SOMAXCONN) < 0) {
        rkv_log(RKV_LOG_ERROR, "listen() failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    // making the listening socket non-blocking 
    if (set_nonblocking(fd) < 0) {
        rkv_log(RKV_LOG_ERROR, "set_nonblocking(listen_fd) failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    rkv_log(RKV_LOG_INFO, "listening on %s:%d", bind_addr, port);
    return fd;
}

//============================================================================================================
// epoll helper functions for adding, modifying, and deleting file descriptors from the epoll instance
//============================================================================================================

//adds a file descriptor to the epoll instance with the specified events and associated pointer
int rkv_epoll_add(int epfd, int fd, uint32_t events, void *ptr) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = events;
    ev.data.ptr = ptr;
    return epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}

//modifies the events and associated pointer for a file descriptor already in the epoll instance
int rkv_epoll_mod(int epfd, int fd, uint32_t events, void *ptr) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = events;
    ev.data.ptr = ptr;
    return epoll_ctl(epfd, EPOLL_CTL_MOD, fd, &ev);
}

//removes a file descriptor from the epoll instance
int rkv_epoll_del(int epfd, int fd) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    return epoll_ctl(epfd, EPOLL_CTL_DEL, fd, &ev);
}

// adds a file descriptor to the epoll instance with the specified events, using the fd itself as the associated data
int rkv_epoll_add_fd(int epfd, int fd, uint32_t events) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = events;
    ev.data.fd = fd;
    return epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}

//============================================================================================================
// accept every client connection that is pending on the listening socket 
// and create a new conn structure for each one
//============================================================================================================

void rkv_accept_all(server_t *srv) {
    for (;;) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);

        //client gets accepted and a new socket(fd) is created for the client connection
        int client_fd = accept(
            srv->listen_fd, 
            (struct sockaddr *)&client_addr, 
            &addr_len);

        if (client_fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break; 
            }
            if (errno == EINTR) continue; 
            rkv_log(RKV_LOG_ERROR, "accept() failed: %s", strerror(errno));
            break;
        }

        if (set_nonblocking(client_fd) < 0) {
            rkv_log(RKV_LOG_ERROR, "set_nonblocking(client_fd) failed: %s", strerror(errno));
            close(client_fd);
            continue;
        }

        rkv_conn_create(srv, client_fd); // defined in connection.c
    }
}