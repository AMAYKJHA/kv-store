#ifndef RKV_RESP_H
#define RKV_RESP_H

#include <stddef.h>
#include <stdint.h>

#include "rkv/util_buf.h"
#include "rkv/util_str.h"

#define RKV_MAX_ARGS 1024
#define RKV_MAX_BULK_SIZE (32 * 1024 * 1024)
#define RKV_MAX_OUTPUT_BUF (64 * 1024 * 1024)

typedef rkv_str rkv_slice;

typedef enum { RESP_COMPLETE, RESP_NEED_MORE, RESP_PROTOCOL_ERROR } resp_status;

typedef struct {
    rkv_slice argv[RKV_MAX_ARGS];
    int argc;
} resp_request;

resp_status resp_parse(unsigned char *buf, size_t len, resp_request *req, size_t *consumed);

int resp_write_simple(rkv_buf *out, const char *s);
int resp_write_error(rkv_buf *out, const char *s);
int resp_write_int(rkv_buf *out, int64_t v);
int resp_write_bulk(rkv_buf *out, const unsigned char *data, size_t len);
int resp_write_nil(rkv_buf *out);
int resp_write_array_header(rkv_buf *out, int64_t n);

#endif
