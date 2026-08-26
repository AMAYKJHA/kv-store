#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rkv/command.h"
#include "rkv/store.h"
#include "rkv/util_buf.h"
#include "rkv/util_clock.h"

static int failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define BASE 1000000 /* arbitrary monotonic base for the mock clock */

static rkv_str mk(const char *s) {
    rkv_str k = {.data = (unsigned char *) s, .len = strlen(s)};
    return k;
}

static int run(store *s, rkv_buf *out, int argc, const char *const *argv) {
    resp_request r;
    r.argc = argc;
    for (int i = 0; i < argc; i++) {
        r.argv[i] = mk(argv[i]);
    }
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

#define RUN(...)                                                                                    \
    do {                                                                                           \
        const char *argv[] = {__VA_ARGS__};                                                        \
        run(s, &out, (int) (sizeof argv / sizeof argv[0]), argv);                                   \
    } while (0)

/* TTL return values and the countdown as the clock advances. */
static void test_ttl_countdown(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);
    rkv_clock_set_mock(BASE);

    RUN("SET", "k", "v");
    expect(&out, "+OK\r\n");
    RUN("TTL", "k"); /* exists, no TTL */
    expect(&out, ":-1\r\n");
    RUN("TTL", "missing"); /* absent */
    expect(&out, ":-2\r\n");

    RUN("EXPIRE", "k", "100");
    expect(&out, ":1\r\n");
    RUN("TTL", "k");
    expect(&out, ":100\r\n");

    rkv_clock_advance(40000);
    RUN("TTL", "k");
    expect(&out, ":60\r\n");

    RUN("EXPIRE", "missing", "100"); /* EXPIRE on absent key */
    expect(&out, ":0\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

/* A key past its TTL reads as absent and is deleted on access. */
static void test_lazy_deletion(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);
    rkv_clock_set_mock(BASE);

    RUN("SET", "k", "v");
    out.len = 0;
    RUN("EXPIRE", "k", "10");
    expect(&out, ":1\r\n");

    rkv_clock_advance(9000);
    RUN("TTL", "k");
    expect(&out, ":1\r\n");

    rkv_clock_advance(2000); /* now past expiry */
    CHECK(store_size(s) == 1); /* not swept yet */
    RUN("GET", "k");
    expect(&out, "$-1\r\n");
    CHECK(store_size(s) == 0); /* the GET evicted it */
    RUN("EXISTS", "k");
    expect(&out, ":0\r\n");
    RUN("TTL", "k");
    expect(&out, ":-2\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

static void test_persist(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);
    rkv_clock_set_mock(BASE);

    RUN("SET", "k", "v");
    out.len = 0;
    RUN("EXPIRE", "k", "100");
    expect(&out, ":1\r\n");
    RUN("PERSIST", "k");
    expect(&out, ":1\r\n");
    RUN("TTL", "k");
    expect(&out, ":-1\r\n");
    RUN("PERSIST", "k"); /* nothing to clear now */
    expect(&out, ":0\r\n");
    RUN("PERSIST", "missing");
    expect(&out, ":0\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

/* EXPIRE with a non-positive TTL deletes the key immediately. */
static void test_expire_nonpositive_deletes(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);
    rkv_clock_set_mock(BASE);

    RUN("SET", "k", "v");
    out.len = 0;
    RUN("EXPIRE", "k", "0");
    expect(&out, ":1\r\n");
    RUN("GET", "k");
    expect(&out, "$-1\r\n");
    CHECK(store_size(s) == 0);

    RUN("SET", "k2", "v");
    out.len = 0;
    RUN("EXPIRE", "k2", "-5");
    expect(&out, ":1\r\n");
    RUN("EXISTS", "k2");
    expect(&out, ":0\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

/* SET clears an existing TTL; INCR preserves it. */
static void test_ttl_interaction(void) {
    store *s = store_create();
    rkv_buf out;
    rkv_buf_init(&out);
    rkv_clock_set_mock(BASE);

    RUN("SET", "k", "v");
    out.len = 0;
    RUN("EXPIRE", "k", "100");
    out.len = 0;
    RUN("SET", "k", "w"); /* overwrite clears TTL */
    expect(&out, "+OK\r\n");
    RUN("TTL", "k");
    expect(&out, ":-1\r\n");

    RUN("SET", "n", "5");
    out.len = 0;
    RUN("EXPIRE", "n", "100");
    out.len = 0;
    RUN("INCR", "n"); /* INCR keeps the TTL */
    expect(&out, ":6\r\n");
    RUN("TTL", "n");
    expect(&out, ":100\r\n");

    rkv_buf_free(&out);
    store_free(s);
}

/* The bounded active sweep evicts expired keys and never touches keys that
   have no TTL. */
static void test_active_expire(void) {
    store *s = store_create();
    rkv_clock_set_mock(BASE);
    rkv_str v = mk("x");
    char buf[32];

    for (int i = 0; i < 100; i++) {
        int n = snprintf(buf, sizeof buf, "vol:%d", i);
        rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
        store_set(s, &k, &v);
        store_expire(s, &k, BASE + 5000);
    }
    for (int i = 0; i < 10; i++) {
        int n = snprintf(buf, sizeof buf, "perm:%d", i);
        rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
        store_set(s, &k, &v);
    }
    CHECK(store_size(s) == 110);

    rkv_clock_advance(6000); /* all vol:* are now expired */

    /* Each call does bounded work; repeated ticks converge on the expired set. */
    for (int i = 0; i < 1000 && store_size(s) > 10; i++) {
        store_active_expire(s);
    }
    CHECK(store_size(s) == 10);

    for (int i = 0; i < 10; i++) {
        int n = snprintf(buf, sizeof buf, "perm:%d", i);
        rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
        CHECK(store_exists(s, &k) == 1);
    }

    store_free(s);
}

int main(void) {
    test_ttl_countdown();
    test_lazy_deletion();
    test_persist();
    test_expire_nonpositive_deletes();
    test_ttl_interaction();
    test_active_expire();
    rkv_clock_use_real();

    if (failures == 0) {
        printf("test_ttl: all checks passed\n");
        return 0;
    }
    fprintf(stderr, "test_ttl: %d check(s) failed\n", failures);
    return 1;
}
