#include <string.h>

#include "rkv/dict.h"
#include "rkv/store.h"
#include "rkv/util_alloc.h"

struct store {
    dict *d;
};

store *store_create(void) {
    store *s = rkv_malloc(sizeof(struct store));
    s->d = dict_create();
    return s;
}

static void rkv_val_free(rkv_val *v) {
    rkv_free(v->str.data);
    rkv_free(v);
}

int store_set(store *s, const rkv_str *key, const rkv_str *val) {
    void *old;
    if (dict_get(s->d, key, &old)) {
        rkv_val_free(old);
    }

    rkv_val *v = rkv_malloc(sizeof(rkv_val));
    v->type = RKV_VAL_STRING;
    v->expire_at = -1;
    v->str.len = val->len;
    v->str.data = rkv_malloc(val->len);
    memcpy(v->str.data, val->data, val->len);

    dict_set(s->d, key, v);
    return 0;
}

int store_get(store *s, const rkv_str *key, rkv_val **out) {
    if (dict_get(s->d, key, (void **) out)) {
        return 1;
    }
    return 0;
}

int store_del(store *s, const rkv_str *key) {
    void *v;
    if (dict_get(s->d, key, &v)) {
        rkv_val_free(v);
        dict_del(s->d, key);
        return 1;
    }
    return 0;
}

int store_exists(store *s, const rkv_str *key) {
    return dict_exists(s->d, key);
}

/* keyspace */
size_t store_size(const store *s) {
    return dict_size(s->d);
}

static void free_val_cb(const rkv_str *key, void *value, void *ctx) {
    (void) key;
    (void) ctx;
    rkv_val_free(value);
}

void store_flush(store *s) {
    dict_iterate(s->d, free_val_cb, NULL);
    dict_flush(s->d);
}

struct iter_ctx {
    void (*cb)(const rkv_str *key, rkv_val *val, void *ctx);
    void *ctx;
};

static void iter_trampoline(const rkv_str *key, void *value, void *ctx) {
    struct iter_ctx *c = ctx;
    c->cb(key, value, c->ctx);
}

void store_iterate(store *s, void (*cb)(const rkv_str *key, rkv_val *val, void *ctx), void *ctx) {
    struct iter_ctx c = {cb, ctx};
    dict_iterate(s->d, iter_trampoline, &c);
}

void store_free(store *s) {
    dict_iterate(s->d, free_val_cb, NULL);
    dict_free(s->d);
    rkv_free(s);
}