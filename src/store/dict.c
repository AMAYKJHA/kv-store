#include <stdint.h>
#include <string.h>

#include "rkv/dict.h"
#include "rkv/util_alloc.h"

#define N_BUCKET_DEFAULT 16 // Initial number of buckets in the dict (always 2^x)

struct entry {
    rkv_str key;
    void *value;
    struct entry *next;
};

struct dict {
    struct entry **buckets;
    size_t nbuckets;
    size_t nused;
    uint64_t seed;
};

// Create hash using FNV-1a algorithm
static uint64_t dict_hash(const dict *d, const rkv_str *key) {
    const uint64_t offset_basis = 14695981039346656037ULL;
    const uint64_t prime = 1099511628211ULL;

    uint64_t hash = offset_basis ^ d->seed;

    for (size_t i = 0; i < key->len; i++) {
        hash ^= key->data[i];
        hash *= prime;
    }
    return hash;
}

static int key_eq(const rkv_str *a, const rkv_str *b) {
    if (a->len == b->len) {
        if (memcmp(a->data, b->data, a->len) == 0) {
            return 1;
        }
    }
    return 0;
}

dict *dict_create(void) {
    dict *dict_ptr = rkv_malloc(sizeof(struct dict));
    dict_ptr->nbuckets = N_BUCKET_DEFAULT;
    dict_ptr->nused = 0;
    dict_ptr->buckets = rkv_calloc(dict_ptr->nbuckets, sizeof(struct entry *));
    dict_ptr->seed = 0;
    return dict_ptr;
}

static void dict_grow(dict *d) {
    struct entry **old = d->buckets;
    size_t old_n = d->nbuckets;
    size_t new_n = old_n * 2;
    struct entry **new_buckets = rkv_calloc(new_n, sizeof(struct entry *));

    for (size_t i = 0; i < old_n; i++) {
        struct entry *e = old[i];
        while (e != NULL) {
            struct entry *next = e->next;
            size_t idx = dict_hash(d, &e->key) & (new_n - 1);
            e->next = new_buckets[idx];
            new_buckets[idx] = e;
            e = next;
        }
    }
    rkv_free(old);
    d->buckets = new_buckets;
    d->nbuckets = new_n;
}

int dict_get(const dict *d, const rkv_str *key, void **out) {
    uint64_t hash = dict_hash(d, key);
    size_t idx = hash & (d->nbuckets - 1);

    struct entry *e = d->buckets[idx];
    while (e != NULL) {
        if (key_eq(&e->key, key)) {
            *out = e->value;
            return 1;
        }
        e = e->next;
    }
    return 0;
}

int dict_set(dict *d, const rkv_str *key, void *value) {
    uint64_t hash = dict_hash(d, key);
    size_t idx = hash & (d->nbuckets - 1);

    for (struct entry *e = d->buckets[idx]; e != NULL; e = e->next) {
        if (key_eq(&e->key, key)) {
            e->value = value;
            return 0;
        }
    }

    struct entry *new_entry = rkv_malloc(sizeof(struct entry));
    new_entry->key.len = key->len;
    new_entry->key.data = rkv_malloc(key->len);
    memcpy(new_entry->key.data, key->data, key->len);
    new_entry->value = value;

    new_entry->next = d->buckets[idx];
    d->buckets[idx] = new_entry;
    d->nused += 1;
    if (d->nused >= d->nbuckets) {
        dict_grow(d);
    }
    return 1;
}

int dict_del(dict *d, const rkv_str *key) {
    uint64_t hash = dict_hash(d, key);
    size_t idx = hash & (d->nbuckets - 1);

    struct entry *e = d->buckets[idx];
    struct entry *prev = NULL;

    while (e != NULL) {
        if (key_eq(&e->key, key)) {
            if (prev == NULL) {
                d->buckets[idx] = e->next;
            } else {
                prev->next = e->next;
            }
            rkv_free(e->key.data);
            rkv_free(e);
            d->nused -= 1;
            return 1;
        }
        prev = e;
        e = e->next;
    }
    return 0;
}
int dict_exists(const dict *d, const rkv_str *key) {
    uint64_t hash = dict_hash(d, key);
    size_t idx = hash & (d->nbuckets - 1);

    struct entry *e = d->buckets[idx];
    while (e != NULL) {
        if (key_eq(&e->key, key)) {
            return 1;
        }
        e = e->next;
    }
    return 0;
}

size_t dict_size(const dict *d) {
    return d->nused;
}

int dict_flush(dict *d) {
    struct entry *e;
    for (size_t i = 0; i < d->nbuckets; i++) {
        e = d->buckets[i];
        while (e != NULL) {
            struct entry *next = e->next;
            rkv_free(e->key.data);
            rkv_free(e);

            e = next;
        }
        d->buckets[i] = NULL;
    }

    d->nused = 0;
    return 0;
}

void dict_free(dict *d) {
    dict_flush(d);
    rkv_free(d->buckets);
    rkv_free(d);
}

void dict_iterate(const dict *d, void (*cb)(const rkv_str *key, void *value, void *ctx),
                  void *ctx) {

    for (size_t i = 0; i < d->nbuckets; i++) {
        for (struct entry *e = d->buckets[i]; e != NULL; e = e->next) {
            cb(&e->key, e->value, ctx);
        }
    }
}

int dict_random_pair(const dict *d, uint64_t r, const rkv_str **key, void **value) {
    if (d->nused == 0) {
        return 0;
    }
    size_t idx = r & (d->nbuckets - 1);
    struct entry *e = d->buckets[idx];
    if (e == NULL) {
        return 0;
    }
    for (uint64_t skip = r >> 32; skip > 0 && e->next != NULL; skip--) {
        e = e->next;
    }
    *key = &e->key;
    *value = e->value;
    return 1;
}
