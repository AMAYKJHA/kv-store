#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rkv/command.h"
#include "rkv/store.h"
#include "rkv/util_buf.h"

static int failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* Build a request from NUL-terminated argv strings (fine for these tests;
   the store is exercised binary-safely by test_dict). */
static resp_request req(int argc, const char *const *argv) {
    resp_request r;
    r.argc = argc;
    for (int i = 0; i < argc; i++) {
        r.argv[i].data = (unsigned char *) argv[i];
        r.argv[i].len = strlen(argv[i]);
    }
    return r;
}

/* Run one command, assert the reply bytes, then clear the buffer. */
static int run(store *s, rkv_buf *out, int argc, const char *const *argv) {
    resp_request r = req(argc, argv);
    return rkv_command_exec(s, &r, out);
}

static void expect(rkv_buf *out, const char *want) {
    size_t wlen = strlen(want);
    CHECK(out->len == wlen && memcmp(out->data, want, wlen) == 0);
    if (out->len != wlen || memcmp(out->data, want, wlen) != 0) {
        fprintf(stderr, "  got:  %.*s\n  want: %s\n", (int) out->len, out->data, want);
    }
    out->len = 0;
}

static int contains(const rkv_buf *out, const char *sub) {
    size_t sl = strlen(sub);
    if (out->len < sl) {
        return 0;
    }
    for (size_t i = 0; i + sl <= out->len; i++) {
        if (memcmp(out->data + i, sub, sl) == 0) {
            return 1;
        }
    }
    return 0;
}

#define RUN(...)                                                                                    \
    do {                                                                                           \
        const char *argv[] = {__VA_ARGS__};                                                        \
        run(s, &out, (int) (sizeof argv / sizeof argv[0]), argv);                                   \
    } while (0)

static void test_ping_echo(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);

    RUN("PING");
    expect(&out, "+PONG\r\n");
    RUN("ping", "hi");
    expect(&out, "$2\r\nhi\r\n");
    RUN("ECHO", "world");
    expect(&out, "$5\r\nworld\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

static void test_set_get_del(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);

    RUN("SET", "k", "hello");
    expect(&out, "+OK\r\n");
    RUN("GET", "k");
    expect(&out, "$5\r\nhello\r\n");
    RUN("GET", "missing");
    expect(&out, "$-1\r\n");

    RUN("EXISTS", "k", "missing", "k");
    expect(&out, ":2\r\n");
    RUN("DEL", "k", "missing");
    expect(&out, ":1\r\n");
    RUN("GET", "k");
    expect(&out, "$-1\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

static void test_incr_decr(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);

    RUN("INCR", "n"); /* missing key starts at 0 */
    expect(&out, ":1\r\n");
    RUN("INCR", "n");
    expect(&out, ":2\r\n");
    RUN("DECR", "n");
    expect(&out, ":1\r\n");

    RUN("SET", "n", "10");
    expect(&out, "+OK\r\n");
    RUN("INCR", "n");
    expect(&out, ":11\r\n");

    RUN("SET", "n", "notanint");
    expect(&out, "+OK\r\n");
    RUN("INCR", "n");
    expect(&out, "-ERR value is not an integer or out of range\r\n");

    RUN("SET", "big", "9223372036854775807");
    expect(&out, "+OK\r\n");
    RUN("INCR", "big");
    expect(&out, "-ERR increment or decrement would overflow\r\n");

    RUN("SET", "small", "-9223372036854775808");
    expect(&out, "+OK\r\n");
    RUN("DECR", "small");
    expect(&out, "-ERR increment or decrement would overflow\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

static void test_keys(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);

    RUN("SET", "foo", "1");
    out.len = 0;
    RUN("SET", "bar", "2");
    out.len = 0;
    RUN("SET", "baz", "3");
    out.len = 0;

    RUN("KEYS", "*");
    CHECK(contains(&out, "*3\r\n"));
    CHECK(contains(&out, "$3\r\nfoo\r\n"));
    CHECK(contains(&out, "$3\r\nbar\r\n"));
    CHECK(contains(&out, "$3\r\nbaz\r\n"));
    out.len = 0;

    RUN("KEYS", "ba?");
    CHECK(contains(&out, "*2\r\n"));
    CHECK(contains(&out, "$3\r\nbar\r\n"));
    CHECK(contains(&out, "$3\r\nbaz\r\n"));
    CHECK(!contains(&out, "foo"));
    out.len = 0;

    RUN("KEYS", "f*");
    expect(&out, "*1\r\n$3\r\nfoo\r\n");

    RUN("KEYS", "nomatch*");
    expect(&out, "*0\r\n");

    RUN("KEYS", "ba[rz]");
    CHECK(contains(&out, "*2\r\n"));
    out.len = 0;

    rkv_buf_free(&out);
    store_free(s);
}

static void test_dbsize_flush(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);

    RUN("DBSIZE");
    expect(&out, ":0\r\n");
    RUN("SET", "a", "1");
    out.len = 0;
    RUN("SET", "b", "2");
    out.len = 0;
    RUN("DBSIZE");
    expect(&out, ":2\r\n");

    RUN("FLUSHDB");
    expect(&out, "+OK\r\n");
    RUN("DBSIZE");
    expect(&out, ":0\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

static void test_command_and_quit(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);

    RUN("COMMAND");
    expect(&out, "*0\r\n");
    RUN("COMMAND", "DOCS");
    expect(&out, "*0\r\n");
    RUN("COMMAND", "COUNT");
    expect(&out, ":16\r\n");

    const char *quit[] = {"QUIT"};
    int close = run(s, &out, 1, quit);
    CHECK(close == 1);
    expect(&out, "+OK\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

static void test_errors(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);

    RUN("NOPE");
    expect(&out, "-ERR unknown command 'NOPE'\r\n");
    RUN("GET");
    expect(&out, "-ERR wrong number of arguments for 'GET'\r\n");
    RUN("SET", "onlykey");
    expect(&out, "-ERR wrong number of arguments for 'SET'\r\n");
    RUN("PING", "a", "b");
    expect(&out, "-ERR wrong number of arguments for 'PING'\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

int main(void) {
    test_ping_echo();
    test_set_get_del();
    test_incr_decr();
    test_keys();
    test_dbsize_flush();
    test_command_and_quit();
    test_errors();

    if (failures == 0) {
        printf("test_command: all checks passed\n");
        return 0;
    }
    fprintf(stderr, "test_command: %d check(s) failed\n", failures);
    return 1;
}
