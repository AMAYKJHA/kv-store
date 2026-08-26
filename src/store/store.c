#include <string.h>

#include "rkv/dict.h"
#include "rkv/store.h"
#include "rkv/util_alloc.h"
#include "rkv/util_clock.h"

struct store {
    dict *d;
    uint64_t rng; /* xorshift state for the active-expiry sampler */
};

store *store_create(void) {
    store *s = rkv_malloc(sizeof(struct store));
    s->d = dict_create();
    s->rng = 0x9E3779B97F4A7C15ULL;
    return s;
}

static void rkv_val_free(rkv_val *v) {
    rkv_free(v->str.data);
    rkv_free(v);
}

static int expired(const rkv_val *v, int64_t now) {
    return v->expire_at != RKV_EXPIRE_NONE && v->expire_at <= now;
}

/* Free a value we already hold and unlink its key from the dict. */
static void drop(store *s, const rkv_str *key, rkv_val *v) {
    rkv_val_free(v);
    dict_del(s->d, key);
}

int store_set(store *s, const rkv_str *key, const rkv_str *val) {
    void *old;
    if (dict_get(s->d, key, &old)) {
        rkv_val_free(old);
    }

    rkv_val *v = rkv_malloc(sizeof(rkv_val));
    v->type = RKV_VAL_STRING;
    v->expire_at = RKV_EXPIRE_NONE;
    v->str.len = val->len;
    v->str.data = rkv_malloc(val->len);
    memcpy(v->str.data, val->data, val->len);

    dict_set(s->d, key, v);
    return 0;
}

int store_get(store *s, const rkv_str *key, rkv_val **out) {
    void *v;
    if (!dict_get(s->d, key, &v)) {
        return 0;
    }
    if (expired(v, rkv_now_ms())) {
        drop(s, key, v);
        return 0;
    }
    *out = v;
    return 1;
}

int store_del(store *s, const rkv_str *key) {
    void *v;
    if (!dict_get(s->d, key, &v)) {
        return 0;
    }
    int was_live = !expired(v, rkv_now_ms());
    drop(s, key, v);
    return was_live; /* an already-expired key counts as absent */
}

int store_exists(store *s, const rkv_str *key) {
    rkv_val *v;
    return store_get(s, key, &v);
}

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

int store_expired(const rkv_val *v) {
    return expired(v, rkv_now_ms());
}

int store_expire(store *s, const rkv_str *key, int64_t expire_at_ms) {
    rkv_val *v;
    if (!store_get(s, key, &v)) {
        return 0;
    }
    v->expire_at = expire_at_ms;
    return 1;
}

int store_persist(store *s, const rkv_str *key) {
    rkv_val *v;
    if (!store_get(s, key, &v) || v->expire_at == RKV_EXPIRE_NONE) {
        return 0;
    }
    v->expire_at = RKV_EXPIRE_NONE;
    return 1;
}

int64_t store_ttl_ms(store *s, const rkv_str *key) {
    rkv_val *v;
    if (!store_get(s, key, &v)) {
        return -2;
    }
    if (v->expire_at == RKV_EXPIRE_NONE) {
        return -1;
    }
    int64_t rem = v->expire_at - rkv_now_ms();
    return rem > 0 ? rem : 0;
}

static uint64_t next_rand(store *s) {
    uint64_t x = s->rng;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    s->rng = x;
    return x;
}

/* Sample a bounded number of random entries, evicting the expired ones. If a
   sample comes back mostly live we stop; a heavily-expired sample resamples,
   up to a fixed cap. Work per call is bounded, so the loop never stalls. */
void store_active_expire(store *s) {
    const int sample = 20;
    const int max_rounds = 4;
    int64_t now = rkv_now_ms();

    for (int round = 0; round < max_rounds; round++) {
        int seen = 0;
        int killed = 0;

        for (int i = 0; i < sample; i++) {
            const rkv_str *key;
            void *v;
            if (!dict_random_pair(s->d, next_rand(s), &key, &v)) {
                continue;
            }
            seen++;
            if (expired(v, now)) {
                drop(s, key, v);
                killed++;
            }
        }

        if (seen == 0 || killed * 4 < seen) {
            break;
        }
    }
}

void store_free(store *s) {
    dict_iterate(s->d, free_val_cb, NULL);
    dict_free(s->d);
    rkv_free(s);
}
