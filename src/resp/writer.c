#include <string.h>

#include "rkv/resp.h"
#include "rkv/util_str.h"

/* The writer does not cap output itself; the connection layer enforces
   RKV_MAX_OUTPUT_BUF and drops a client whose queued replies exceed it. */
static int append(rkv_buf *out, const void *data, size_t len) {
    return rkv_buf_append(out, data, len, SIZE_MAX);
}

static int rollback(rkv_buf *out, size_t mark) {
    out->len = mark;
    return -1;
}

static int write_line(rkv_buf *out, char type, const char *s, size_t len) {
    size_t mark = out->len;

    if (append(out, &type, 1) < 0 || append(out, s, len) < 0 || append(out, "\r\n", 2) < 0) {
        return rollback(out, mark);
    }
    return 0;
}

static int write_number_line(rkv_buf *out, char type, int64_t v) {
    char num[24];

    int n = rkv_i64_to_str(v, num, sizeof num);
    if (n < 0) {
        return -1;
    }
    return write_line(out, type, num, (size_t) n);
}

int resp_write_simple(rkv_buf *out, const char *s) {
    return write_line(out, '+', s, strlen(s));
}

int resp_write_error(rkv_buf *out, const char *s) {
    return write_line(out, '-', s, strlen(s));
}

int resp_write_int(rkv_buf *out, int64_t v) {
    return write_number_line(out, ':', v);
}

int resp_write_bulk(rkv_buf *out, const unsigned char *data, size_t len) {
    size_t mark = out->len;

    if (write_number_line(out, '$', (int64_t) len) < 0) {
        return -1;
    }
    if (len > 0 && append(out, data, len) < 0) {
        return rollback(out, mark);
    }
    if (append(out, "\r\n", 2) < 0) {
        return rollback(out, mark);
    }
    return 0;
}

int resp_write_nil(rkv_buf *out) {
    return append(out, "$-1\r\n", 5);
}

int resp_write_array_header(rkv_buf *out, int64_t n) {
    return write_number_line(out, '*', n);
}
