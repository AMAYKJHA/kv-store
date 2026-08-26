#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rkv/resp.h"
#include "rkv/util_alloc.h"
#include "rkv/util_buf.h"

static int failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define LIT(s) (s), sizeof(s) - 1

static resp_status parse(char *frame, size_t len, resp_request *req, size_t *consumed) {
    return resp_parse((unsigned char *) frame, len, req, consumed);
}

static int arg_eq(const rkv_slice *a, const char *s, size_t len) {
    return a->len == len && memcmp(a->data, s, len) == 0;
}

#define ARG(a, s) arg_eq(a, LIT(s))

static int buf_eq(const rkv_buf *b, const char *s, size_t len) {
    return b->len == len && memcmp(b->data, s, len) == 0;
}

#define BUF(b, s) buf_eq(b, LIT(s))

static void check_status(char *frame, resp_status want) {
    resp_request req;
    size_t consumed = SIZE_MAX;

    resp_status st = resp_parse((unsigned char *) frame, strlen(frame), &req, &consumed);
    if (st != want) {
        fprintf(stderr, "FAIL %s: status %d, want %d, frame [%s]\n", __FILE__, st, want, frame);
        failures++;
        return;
    }
    if (st != RESP_COMPLETE && consumed != 0) {
        fprintf(stderr, "FAIL %s: consumed %zu, want 0, frame [%s]\n", __FILE__, consumed, frame);
        failures++;
    }
}

static void test_single_command(void) {
    resp_request req;
    size_t consumed = 0;
    char frame[] = "*1\r\n$4\r\nPING\r\n";

    CHECK(parse(frame, sizeof frame - 1, &req, &consumed) == RESP_COMPLETE);
    CHECK(req.argc == 1);
    CHECK(ARG(&req.argv[0], "PING"));
    CHECK(consumed == sizeof frame - 1);
}

static void test_multi_arg(void) {
    resp_request req;
    size_t consumed = 0;
    char frame[] = "*3\r\n$3\r\nSET\r\n$5\r\nmykey\r\n$5\r\nhello\r\n";

    CHECK(parse(frame, sizeof frame - 1, &req, &consumed) == RESP_COMPLETE);
    CHECK(req.argc == 3);
    CHECK(ARG(&req.argv[0], "SET"));
    CHECK(ARG(&req.argv[1], "mykey"));
    CHECK(ARG(&req.argv[2], "hello"));
    CHECK(consumed == sizeof frame - 1);
}

static void test_argv_borrows_input(void) {
    resp_request req;
    size_t consumed = 0;
    char frame[] = "*2\r\n$3\r\nGET\r\n$5\r\nmykey\r\n";

    CHECK(parse(frame, sizeof frame - 1, &req, &consumed) == RESP_COMPLETE);
    CHECK((char *) req.argv[0].data == frame + 8);
    CHECK((char *) req.argv[1].data == frame + 17);
}

static void test_empty_bulk(void) {
    resp_request req;
    size_t consumed = 0;
    char frame[] = "*2\r\n$4\r\nECHO\r\n$0\r\n\r\n";

    CHECK(parse(frame, sizeof frame - 1, &req, &consumed) == RESP_COMPLETE);
    CHECK(req.argc == 2);
    CHECK(ARG(&req.argv[0], "ECHO"));
    CHECK(req.argv[1].len == 0);
    CHECK(consumed == sizeof frame - 1);
}

static void test_binary_safe(void) {
    resp_request req;
    size_t consumed = 0;
    char frame[] = "*3\r\n$3\r\nSET\r\n$3\r\na\0b\r\n$4\r\nx\r\ny\r\n";

    CHECK(parse(frame, sizeof frame - 1, &req, &consumed) == RESP_COMPLETE);
    CHECK(req.argc == 3);
    CHECK(ARG(&req.argv[1], "a\0b"));
    CHECK(ARG(&req.argv[2], "x\r\ny"));
    CHECK(consumed == sizeof frame - 1);
}

static void test_fragmented(void) {
    resp_request req;
    char frame[] = "*2\r\n$3\r\nGET\r\n$5\r\nmykey\r\n";
    size_t full = sizeof frame - 1;
    int ok = 1;

    for (size_t n = 0; n < full; n++) {
        size_t consumed = SIZE_MAX;
        if (parse(frame, n, &req, &consumed) != RESP_NEED_MORE || consumed != 0 ||
            req.argc != 0) {
            ok = 0;
            break;
        }
    }
    CHECK(ok);

    size_t consumed = 0;
    CHECK(parse(frame, full, &req, &consumed) == RESP_COMPLETE);
    CHECK(consumed == full);
}

static void test_pipelined(void) {
    resp_request req;
    size_t consumed = 0;
    char frame[] = "*1\r\n$4\r\nPING\r\n*2\r\n$4\r\nECHO\r\n$2\r\nhi\r\n";
    size_t full = sizeof frame - 1;
    size_t pos = 0;

    CHECK(parse(frame, full, &req, &consumed) == RESP_COMPLETE);
    CHECK(req.argc == 1);
    CHECK(ARG(&req.argv[0], "PING"));
    CHECK(consumed == 14);
    pos += consumed;

    CHECK(parse(frame + pos, full - pos, &req, &consumed) == RESP_COMPLETE);
    CHECK(req.argc == 2);
    CHECK(ARG(&req.argv[0], "ECHO"));
    CHECK(ARG(&req.argv[1], "hi"));
    CHECK(consumed == 22);
    pos += consumed;

    CHECK(pos == full);
    CHECK(parse(frame + pos, full - pos, &req, &consumed) == RESP_NEED_MORE);
}

static void test_complete_then_partial(void) {
    resp_request req;
    size_t consumed = 0;
    char frame[] = "*1\r\n$4\r\nPING\r\n*3\r\n$3\r\nSE";
    size_t full = sizeof frame - 1;

    CHECK(parse(frame, full, &req, &consumed) == RESP_COMPLETE);
    CHECK(ARG(&req.argv[0], "PING"));
    CHECK(consumed == 14);

    CHECK(parse(frame + consumed, full - consumed, &req, &consumed) == RESP_NEED_MORE);
    CHECK(consumed == 0);
}

static void test_need_more(void) {
    static char *const partials[] = {
        "*",
        "*1",
        "*1\r",
        "*1\r\n",
        "*1\r\n$",
        "*1\r\n$4",
        "*1\r\n$4\r",
        "*1\r\n$4\r\n",
        "*1\r\n$4\r\nPI",
        "*1\r\n$4\r\nPING",
        "*1\r\n$4\r\nPING\r",
        "*1024\r\n",
        "*2\r\n$4\r\nECHO\r\n",
        "*2\r\n$4\r\nECHO\r\n$2\r\nh",
    };

    for (size_t i = 0; i < sizeof partials / sizeof partials[0]; i++) {
        check_status(partials[i], RESP_NEED_MORE);
    }
}

static void test_malformed(void) {
    static char *const bad[] = {
        "+OK\r\n",
        ":1\r\n",
        "-ERR nope\r\n",
        "$3\r\nfoo\r\n",
        "hello\r\n",
        "\r\n",
        "*abc\r\n",
        "* 1\r\n",
        "*+1\r\n",
        "*01\r\n",
        "*1.5\r\n",
        "*\r\n",
        "*0\r\n",
        "*-1\r\n",
        "*1025\r\n",
        "*99999999999999999999\r\n",
        "*1\r\n+PING\r\n",
        "*1\r\n*1\r\n$4\r\nPING\r\n",
        "*1\r\n$abc\r\n",
        "*1\r\n$ 4\r\nPING\r\n",
        "*1\r\n$04\r\nPING\r\n",
        "*1\r\n$-1\r\n",
        "*1\r\n$-2\r\n",
        "*1\r\n$33554433\r\n",
        "*1\r\n$4\r\nPINGX\r\n",
        "*1\r\n$4\r\nPING\n\r",
        "*1\r\n$4\r\nPING\r\r",
        "*2\r\n$4\r\nECHO\r\n$1\r\nxy\r\n",
    };

    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        check_status(bad[i], RESP_PROTOCOL_ERROR);
    }
}

static void test_oversized_header_line(void) {
    resp_request req;
    size_t consumed = 0;
    char frame[64];

    memset(frame, '1', sizeof frame);
    frame[0] = '*';
    CHECK(parse(frame, sizeof frame, &req, &consumed) == RESP_PROTOCOL_ERROR);

    memset(frame, '1', sizeof frame);
    frame[0] = '*';
    frame[1] = '1';
    frame[2] = '\r';
    frame[3] = '\n';
    frame[4] = '$';
    CHECK(parse(frame, sizeof frame, &req, &consumed) == RESP_PROTOCOL_ERROR);
}

static void test_max_args_boundary(void) {
    resp_request req;
    size_t consumed = 0;
    rkv_buf b;
    int ok = 1;

    rkv_buf_init(&b);
    CHECK(resp_write_array_header(&b, RKV_MAX_ARGS) == 0);
    for (int i = 0; i < RKV_MAX_ARGS; i++) {
        if (resp_write_bulk(&b, (const unsigned char *) "x", 1) != 0) {
            ok = 0;
            break;
        }
    }
    CHECK(ok);

    CHECK(resp_parse(b.data, b.len, &req, &consumed) == RESP_COMPLETE);
    CHECK(req.argc == RKV_MAX_ARGS);
    CHECK(consumed == b.len);
    CHECK(ARG(&req.argv[RKV_MAX_ARGS - 1], "x"));

    rkv_buf_free(&b);
}

static void test_exact_buffer_bounds(void) {
    static char *const fixtures[] = {
        "*1\r\n$4\r\nPING\r\n",
        "*3\r\n$3\r\nSET\r\n$5\r\nmykey\r\n$5\r\nhello\r\n",
        "*2\r\n$4\r\nECHO\r\n$0\r\n\r\n",
        "*1\r\n$abc\r\n",
        "*1025\r\n",
        "*1\r\n$33554433\r\n",
        "*1\r\n$4\r\nPINGX\r\n",
    };

    resp_request req;
    int ok = 1;

    for (size_t f = 0; f < sizeof fixtures / sizeof fixtures[0]; f++) {
        size_t full = strlen(fixtures[f]);
        for (size_t n = 1; n <= full; n++) {
            unsigned char *p = rkv_malloc(n);
            size_t consumed = SIZE_MAX;

            memcpy(p, fixtures[f], n);
            resp_status st = resp_parse(p, n, &req, &consumed);
            rkv_free(p);

            if (n < full && st == RESP_COMPLETE) {
                ok = 0;
            }
            if (st != RESP_COMPLETE && consumed != 0) {
                ok = 0;
            }
        }
    }
    CHECK(ok);
}

static void test_write_simple_and_error(void) {
    rkv_buf b;
    rkv_buf_init(&b);

    CHECK(resp_write_simple(&b, "OK") == 0);
    CHECK(BUF(&b, "+OK\r\n"));
    b.len = 0;

    CHECK(resp_write_simple(&b, "PONG") == 0);
    CHECK(BUF(&b, "+PONG\r\n"));
    b.len = 0;

    CHECK(resp_write_error(&b, "ERR unknown command 'foo'") == 0);
    CHECK(BUF(&b, "-ERR unknown command 'foo'\r\n"));

    rkv_buf_free(&b);
}

static void test_write_int(void) {
    rkv_buf b;
    rkv_buf_init(&b);

    CHECK(resp_write_int(&b, 0) == 0);
    CHECK(BUF(&b, ":0\r\n"));
    b.len = 0;

    CHECK(resp_write_int(&b, 42) == 0);
    CHECK(BUF(&b, ":42\r\n"));
    b.len = 0;

    CHECK(resp_write_int(&b, -1) == 0);
    CHECK(BUF(&b, ":-1\r\n"));
    b.len = 0;

    CHECK(resp_write_int(&b, INT64_MAX) == 0);
    CHECK(BUF(&b, ":9223372036854775807\r\n"));
    b.len = 0;

    CHECK(resp_write_int(&b, INT64_MIN) == 0);
    CHECK(BUF(&b, ":-9223372036854775808\r\n"));

    rkv_buf_free(&b);
}

static void test_write_bulk(void) {
    rkv_buf b;
    rkv_buf_init(&b);

    CHECK(resp_write_bulk(&b, (const unsigned char *) "hello", 5) == 0);
    CHECK(BUF(&b, "$5\r\nhello\r\n"));
    b.len = 0;

    CHECK(resp_write_bulk(&b, (const unsigned char *) "", 0) == 0);
    CHECK(BUF(&b, "$0\r\n\r\n"));
    b.len = 0;

    CHECK(resp_write_bulk(&b, NULL, 0) == 0);
    CHECK(BUF(&b, "$0\r\n\r\n"));
    b.len = 0;

    CHECK(resp_write_bulk(&b, (const unsigned char *) "a\0b\r\nc", 6) == 0);
    CHECK(BUF(&b, "$6\r\na\0b\r\nc\r\n"));

    rkv_buf_free(&b);
}

static void test_write_nil(void) {
    rkv_buf b;
    rkv_buf_init(&b);

    CHECK(resp_write_nil(&b) == 0);
    CHECK(BUF(&b, "$-1\r\n"));

    rkv_buf_free(&b);
}

static void test_write_array(void) {
    rkv_buf b;
    rkv_buf_init(&b);

    CHECK(resp_write_array_header(&b, 0) == 0);
    CHECK(BUF(&b, "*0\r\n"));
    b.len = 0;

    CHECK(resp_write_array_header(&b, 2) == 0);
    CHECK(resp_write_bulk(&b, (const unsigned char *) "a", 1) == 0);
    CHECK(resp_write_bulk(&b, (const unsigned char *) "bbb", 3) == 0);
    CHECK(BUF(&b, "*2\r\n$1\r\na\r\n$3\r\nbbb\r\n"));

    rkv_buf_free(&b);
}

static void test_round_trip(void) {
    resp_request req;
    size_t consumed = 0;
    rkv_buf b;

    rkv_buf_init(&b);
    CHECK(resp_write_array_header(&b, 3) == 0);
    CHECK(resp_write_bulk(&b, (const unsigned char *) "SET", 3) == 0);
    CHECK(resp_write_bulk(&b, (const unsigned char *) "k\0y", 3) == 0);
    CHECK(resp_write_bulk(&b, (const unsigned char *) "v\r\nv", 4) == 0);

    CHECK(resp_parse(b.data, b.len, &req, &consumed) == RESP_COMPLETE);
    CHECK(req.argc == 3);
    CHECK(ARG(&req.argv[0], "SET"));
    CHECK(ARG(&req.argv[1], "k\0y"));
    CHECK(ARG(&req.argv[2], "v\r\nv"));
    CHECK(consumed == b.len);

    rkv_buf_free(&b);
}

int main(void) {
    test_single_command();
    test_multi_arg();
    test_argv_borrows_input();
    test_empty_bulk();
    test_binary_safe();
    test_fragmented();
    test_pipelined();
    test_complete_then_partial();
    test_need_more();
    test_malformed();
    test_oversized_header_line();
    test_max_args_boundary();
    test_exact_buffer_bounds();
    test_write_simple_and_error();
    test_write_int();
    test_write_bulk();
    test_write_nil();
    test_write_array();
    test_round_trip();

    if (failures == 0) {
        printf("test_resp: all checks passed\n");
        return 0;
    }
    fprintf(stderr, "test_resp: %d check(s) failed\n", failures);
    return 1;
}
