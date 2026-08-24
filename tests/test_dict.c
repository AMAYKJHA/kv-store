#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rkv/dict.h"

static int failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,    \
                    #cond);                                            \
            failures++;                                                \
        }                                                              \
    } while (0)

/* Build an rkv_str view over a C-string literal (borrowed; dict copies it). */
static rkv_str mk(const char *s) {
    rkv_str k;
    k.data = (unsigned char *) s;
    k.len = strlen(s);
    return k;
}

/* Values are small integers smuggled through void* so nothing needs freeing. */
static void *ival(intptr_t i) {
    return (void *) i;
}

static void test_empty(void) {
    dict *d = dict_create();
    void *out;
    rkv_str k = mk("missing");

    CHECK(dict_size(d) == 0);
    CHECK(dict_get(d, &k, &out) == 0);
    CHECK(dict_exists(d, &k) == 0);
    CHECK(dict_del(d, &k) == 0);

    dict_free(d);
}

static void test_set_get(void) {
    dict *d = dict_create();
    void *out;
    rkv_str a = mk("alpha"), b = mk("beta"), g = mk("gamma");

    CHECK(dict_set(d, &a, ival(1)) == 1); /* new */
    CHECK(dict_set(d, &b, ival(2)) == 1);
    CHECK(dict_set(d, &g, ival(3)) == 1);
    CHECK(dict_size(d) == 3);

    CHECK(dict_get(d, &a, &out) == 1 && (intptr_t) out == 1);
    CHECK(dict_get(d, &b, &out) == 1 && (intptr_t) out == 2);
    CHECK(dict_get(d, &g, &out) == 1 && (intptr_t) out == 3);
    CHECK(dict_exists(d, &a) == 1);

    dict_free(d);
}

static void test_overwrite(void) {
    dict *d = dict_create();
    void *out;
    rkv_str k = mk("key");

    CHECK(dict_set(d, &k, ival(10)) == 1); /* inserted */
    CHECK(dict_size(d) == 1);
    CHECK(dict_set(d, &k, ival(20)) == 0); /* overwrote, not new */
    CHECK(dict_size(d) == 1);              /* counter must NOT grow */
    CHECK(dict_get(d, &k, &out) == 1 && (intptr_t) out == 20);

    dict_free(d);
}

static void test_delete(void) {
    dict *d = dict_create();
    void *out;
    rkv_str a = mk("a"), b = mk("b");

    dict_set(d, &a, ival(1));
    dict_set(d, &b, ival(2));
    CHECK(dict_size(d) == 2);

    CHECK(dict_del(d, &a) == 1);
    CHECK(dict_size(d) == 1);
    CHECK(dict_get(d, &a, &out) == 0);  /* gone */
    CHECK(dict_exists(d, &a) == 0);
    CHECK(dict_del(d, &a) == 0);        /* second delete is a no-op */
    CHECK(dict_get(d, &b, &out) == 1);  /* neighbor survives */

    dict_free(d);
}

/* Keys that share a byte prefix but differ in length/content exercise the
   key comparison path (length-first, then memcmp). */
static void test_key_compare(void) {
    dict *d = dict_create();
    void *out;
    rkv_str k1 = mk("ab");
    rkv_str k2 = mk("abc");   /* prefix of nothing here, but shares "ab" */

    dict_set(d, &k1, ival(1));
    dict_set(d, &k2, ival(2));
    CHECK(dict_size(d) == 2);
    CHECK(dict_get(d, &k1, &out) == 1 && (intptr_t) out == 1);
    CHECK(dict_get(d, &k2, &out) == 1 && (intptr_t) out == 2);

    /* Binary-safe: embedded NUL must not truncate the key. */
    rkv_str n1, n2;
    n1.data = (unsigned char *) "x\0one";
    n1.len = 5;
    n2.data = (unsigned char *) "x\0two";
    n2.len = 5;
    dict_set(d, &n1, ival(100));
    dict_set(d, &n2, ival(200));
    CHECK(dict_get(d, &n1, &out) == 1 && (intptr_t) out == 100);
    CHECK(dict_get(d, &n2, &out) == 1 && (intptr_t) out == 200);
    CHECK(dict_size(d) == 4);

    dict_free(d);
}

#define SCALE 5000

/* Insert many keys to force repeated growth/rehash, then verify every key
   still resolves to its value and the counter is exact. */
static void test_scale_growth(void) {
    dict *d = dict_create();
    char buf[32];
    void *out;

    for (int i = 0; i < SCALE; i++) {
        int n = snprintf(buf, sizeof buf, "key:%d", i);
        rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
        CHECK(dict_set(d, &k, ival(i)) == 1);
    }
    CHECK(dict_size(d) == SCALE);

    /* All keys survive rehashing with correct values. */
    int ok = 1;
    for (int i = 0; i < SCALE; i++) {
        int n = snprintf(buf, sizeof buf, "key:%d", i);
        rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
        if (dict_get(d, &k, &out) != 1 || (intptr_t) out != i) {
            ok = 0;
            break;
        }
    }
    CHECK(ok);

    /* Delete the even half; counter and membership stay consistent. */
    for (int i = 0; i < SCALE; i += 2) {
        int n = snprintf(buf, sizeof buf, "key:%d", i);
        rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
        CHECK(dict_del(d, &k) == 1);
    }
    CHECK(dict_size(d) == SCALE / 2);

    ok = 1;
    for (int i = 0; i < SCALE; i++) {
        int n = snprintf(buf, sizeof buf, "key:%d", i);
        rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
        int found = dict_get(d, &k, &out);
        int expect = (i % 2 == 1);   /* odd keys remain */
        if (found != expect) {
            ok = 0;
            break;
        }
    }
    CHECK(ok);

    dict_free(d);
}

static void count_cb(const rkv_str *key, void *value, void *ctx) {
    (void) key;
    (void) value;
    size_t *n = ctx;
    (*n)++;
}

static void test_iterate(void) {
    dict *d = dict_create();
    rkv_str a = mk("a"), b = mk("b"), c = mk("c");
    dict_set(d, &a, ival(1));
    dict_set(d, &b, ival(2));
    dict_set(d, &c, ival(3));

    size_t seen = 0;
    dict_iterate(d, count_cb, &seen);
    CHECK(seen == 3);
    CHECK(seen == dict_size(d));

    dict_free(d);
}

static void test_flush(void) {
    dict *d = dict_create();
    void *out;
    rkv_str a = mk("a"), b = mk("b");

    dict_set(d, &a, ival(1));
    dict_set(d, &b, ival(2));
    CHECK(dict_size(d) == 2);

    dict_flush(d);
    CHECK(dict_size(d) == 0);
    CHECK(dict_get(d, &a, &out) == 0);

    /* Dict must stay usable after a flush. */
    CHECK(dict_set(d, &a, ival(9)) == 1);
    CHECK(dict_size(d) == 1);
    CHECK(dict_get(d, &a, &out) == 1 && (intptr_t) out == 9);

    dict_free(d);
}

/* create -> heavy churn -> free, to shake out leaks under ASan. */
static void test_churn(void) {
    dict *d = dict_create();
    char buf[32];

    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 1000; i++) {
            int n = snprintf(buf, sizeof buf, "c%d", i);
            rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
            dict_set(d, &k, ival(i));
        }
        for (int i = 0; i < 1000; i++) {
            int n = snprintf(buf, sizeof buf, "c%d", i);
            rkv_str k = {.data = (unsigned char *) buf, .len = (size_t) n};
            dict_del(d, &k);
        }
        CHECK(dict_size(d) == 0);
    }

    dict_free(d);
}

int main(void) {
    test_empty();
    test_set_get();
    test_overwrite();
    test_delete();
    test_key_compare();
    test_scale_growth();
    test_iterate();
    test_flush();
    test_churn();

    if (failures == 0) {
        printf("test_dict: all checks passed\n");
        return 0;
    }
    fprintf(stderr, "test_dict: %d check(s) failed\n", failures);
    return 1;
}
