#ifndef RKV_STORE_H
#define RKV_STORE_H

#include "rkv/util_str.h"

typedef enum { RKV_VAL_STRING } rkv_type;

typedef struct {
    rkv_type type;
    rkv_str str;
    int64_t expire_at;
} rkv_val;

typedef struct store store;

/* lifecycle */
store *store_create(void);
void store_free(store *s);

/* core string ops */
int store_set(store *s, const rkv_str *key, const rkv_str *val);
int store_get(store *s, const rkv_str *key, rkv_val **out);
int store_del(store *s, const rkv_str *key);
int store_exists(store *s, const rkv_str *key);

/* keyspace */
size_t store_size(const store *s);
void store_flush(store *s);
void store_iterate(store *s, void (*cb)(const rkv_str *key, rkv_val *val, void *ctx), void *ctx);

#endif
