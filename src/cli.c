#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "rkv/resp.h"
#include "rkv/util_buf.h"

#define LINE_MAX_LEN (64 * 1024)
#define MAX_TOKENS   1024

static int connect_to(const char *host, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short) port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        fprintf(stderr, "invalid host address: %s\n", host);
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *) &addr, sizeof addr) < 0) {
        fprintf(stderr, "connect to %s:%d failed: %s\n", host, port, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const unsigned char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, data + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        sent += (size_t) n;
    }
    return 0;
}

/* Split a line on whitespace in place; fills tok/len with borrowed slices. */
static int tokenize(char *line, char **tok, size_t *len, int max) {
    int n = 0;
    char *p = line;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        if (!*p) {
            break;
        }
        if (n >= max) {
            return -1;
        }
        char *start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            p++;
        }
        tok[n] = start;
        len[n] = (size_t) (p - start);
        n++;
        if (*p) {
            *p++ = '\0'; /* terminate the token so it is also a C-string */
        }
    }
    return n;
}

/* A small buffered reader so replies can be decoded a byte or line at a time. */
typedef struct {
    int fd;
    unsigned char buf[8192];
    size_t len;
    size_t pos;
} reader;

static int fill(reader *r) {
    if (r->pos < r->len) {
        return 1;
    }
    ssize_t n = read(r->fd, r->buf, sizeof r->buf);
    if (n <= 0) {
        return 0;
    }
    r->len = (size_t) n;
    r->pos = 0;
    return 1;
}

static int read_byte(reader *r, unsigned char *out) {
    if (!fill(r)) {
        return 0;
    }
    *out = r->buf[r->pos++];
    return 1;
}

/* Read up to (and consuming) CRLF into dst; returns line length or -1. */
static long read_line(reader *r, char *dst, size_t cap) {
    size_t i = 0;
    for (;;) {
        unsigned char c;
        if (!read_byte(r, &c)) {
            return -1;
        }
        if (c == '\r') {
            unsigned char lf;
            if (!read_byte(r, &lf) || lf != '\n') {
                return -1;
            }
            dst[i] = '\0';
            return (long) i;
        }
        if (i + 1 >= cap) {
            return -1;
        }
        dst[i++] = (char) c;
    }
}

/* Stream len payload bytes to stdout inside quotes, then consume the CRLF. */
static int print_bulk(reader *r, long len) {
    fputc('"', stdout);
    while (len > 0) {
        if (!fill(r)) {
            return -1;
        }
        size_t avail = r->len - r->pos;
        size_t take = (size_t) len < avail ? (size_t) len : avail;
        fwrite(r->buf + r->pos, 1, take, stdout);
        r->pos += take;
        len -= (long) take;
    }
    fputc('"', stdout);

    unsigned char cr, lf;
    if (!read_byte(r, &cr) || !read_byte(r, &lf)) {
        return -1;
    }
    return 0;
}

static int print_reply(reader *r) {
    unsigned char type;
    if (!read_byte(r, &type)) {
        return -1;
    }

    char line[64];
    switch (type) {
    case '+':
        if (read_line(r, line, sizeof line) < 0) {
            return -1;
        }
        printf("%s\n", line);
        return 0;
    case '-':
        if (read_line(r, line, sizeof line) < 0) {
            return -1;
        }
        printf("(error) %s\n", line);
        return 0;
    case ':':
        if (read_line(r, line, sizeof line) < 0) {
            return -1;
        }
        printf("(integer) %s\n", line);
        return 0;
    case '$': {
        if (read_line(r, line, sizeof line) < 0) {
            return -1;
        }
        long n = atol(line);
        if (n < 0) {
            printf("(nil)\n");
            return 0;
        }
        if (print_bulk(r, n) < 0) {
            return -1;
        }
        fputc('\n', stdout);
        return 0;
    }
    case '*': {
        if (read_line(r, line, sizeof line) < 0) {
            return -1;
        }
        long n = atol(line);
        if (n < 0) {
            printf("(nil)\n");
            return 0;
        }
        if (n == 0) {
            printf("(empty array)\n");
            return 0;
        }
        for (long i = 0; i < n; i++) {
            printf("%ld) ", i + 1);
            if (print_reply(r) < 0) {
                return -1;
            }
        }
        return 0;
    }
    default:
        fprintf(stderr, "protocol error: unexpected reply byte 0x%02x\n", type);
        return -1;
    }
}

static int send_command(int fd, char **tok, const size_t *len, int n) {
    rkv_buf req;
    rkv_buf_init(&req);

    int ok = resp_write_array_header(&req, n) == 0;
    for (int i = 0; ok && i < n; i++) {
        ok = resp_write_bulk(&req, (const unsigned char *) tok[i], len[i]) == 0;
    }
    if (!ok) {
        rkv_buf_free(&req);
        fprintf(stderr, "request too large\n");
        return -1;
    }

    int rc = send_all(fd, req.data, req.len);
    rkv_buf_free(&req);
    return rc;
}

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

    int fd = connect_to(host, port);
    if (fd < 0) {
        return 1;
    }

    reader rd = {.fd = fd};
    int interactive = isatty(STDIN_FILENO);
    char line[LINE_MAX_LEN];

    for (;;) {
        if (interactive) {
            printf("%s:%d> ", host, port);
            fflush(stdout);
        }
        if (fgets(line, sizeof line, stdin) == NULL) {
            break;
        }

        char *tok[MAX_TOKENS];
        size_t len[MAX_TOKENS];
        int n = tokenize(line, tok, len, MAX_TOKENS);
        if (n <= 0) {
            continue;
        }
        if (n == 1 && (strcasecmp(tok[0], "quit") == 0 || strcasecmp(tok[0], "exit") == 0)) {
            break;
        }

        if (send_command(fd, tok, len, n) < 0) {
            fprintf(stderr, "connection lost\n");
            break;
        }
        if (print_reply(&rd) < 0) {
            fprintf(stderr, "server closed the connection\n");
            break;
        }
    }

    close(fd);
    return 0;
}
