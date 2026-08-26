#include <string.h>

#include "rkv/resp.h"
#include "rkv/util_str.h"

#define HEADER_LINE_MAX 24

typedef enum { HDR_OK, HDR_NEED_MORE, HDR_ERROR } hdr_status;

static const unsigned char *find_crlf(const unsigned char *buf, size_t len) {
    const unsigned char *p = buf;
    size_t left = len;

    while (left >= 2) {
        const unsigned char *cr = memchr(p, '\r', left - 1);
        if (cr == NULL) {
            return NULL;
        }
        if (cr[1] == '\n') {
            return cr;
        }
        left -= (size_t) (cr - p) + 1;
        p = cr + 1;
    }
    return NULL;
}

static hdr_status parse_header(const unsigned char *buf, size_t len, unsigned char type,
                              int64_t *out, size_t *consumed) {
    if (len == 0) {
        return HDR_NEED_MORE;
    }
    if (buf[0] != type) {
        return HDR_ERROR;
    }

    const unsigned char *crlf = find_crlf(buf, len);
    if (crlf == NULL) {
        return len > HEADER_LINE_MAX ? HDR_ERROR : HDR_NEED_MORE;
    }

    size_t line = (size_t) (crlf - buf);
    if (rkv_str_to_i64((const char *) buf + 1, line - 1, out) < 0) {
        return HDR_ERROR;
    }

    *consumed = line + 2;
    return HDR_OK;
}

resp_status resp_parse(unsigned char *buf, size_t len, resp_request *req, size_t *consumed) {
    req->argc = 0;
    *consumed = 0;

    int64_t nargs = 0;
    size_t used = 0;

    switch (parse_header(buf, len, '*', &nargs, &used)) {
    case HDR_NEED_MORE:
        return RESP_NEED_MORE;
    case HDR_ERROR:
        return RESP_PROTOCOL_ERROR;
    case HDR_OK:
        break;
    }

    if (nargs < 1 || nargs > RKV_MAX_ARGS) {
        return RESP_PROTOCOL_ERROR;
    }

    size_t pos = used;

    for (int64_t i = 0; i < nargs; i++) {
        int64_t blen = 0;

        switch (parse_header(buf + pos, len - pos, '$', &blen, &used)) {
        case HDR_NEED_MORE:
            return RESP_NEED_MORE;
        case HDR_ERROR:
            return RESP_PROTOCOL_ERROR;
        case HDR_OK:
            break;
        }

        if (blen < 0 || blen > RKV_MAX_BULK_SIZE) {
            return RESP_PROTOCOL_ERROR;
        }
        pos += used;

        size_t payload = (size_t) blen;
        if (len - pos < payload + 2) {
            return RESP_NEED_MORE;
        }
        if (buf[pos + payload] != '\r' || buf[pos + payload + 1] != '\n') {
            return RESP_PROTOCOL_ERROR;
        }

        req->argv[i].data = buf + pos;
        req->argv[i].len = payload;
        pos += payload + 2;
    }

    req->argc = (int) nargs;
    *consumed = pos;
    return RESP_COMPLETE;
}
