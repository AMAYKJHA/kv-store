#ifndef RKV_DICT_H
#define RKV_DICT_H

#include "rkv/util_str.h"

typedef struct dict dict;

dict *dict_create(void);
void dict_free(dict *d);

int dict_get(const dict *d, const rkv_str *key, void **out);
int dict_set(dict *d, const rkv_str *key, void *value);
int dict_del(dict *d, const rkv_str *key);
int dict_exists(const dict *d, const rkv_str *key);

size_t dict_size(const dict *d);
int dict_flush(dict *d);
void dict_iterate(const dict *d, void (*cb)(const rkv_str *key, void *value, void *ctx), void *ctx);

#endif