#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rkv/command.h"
#include "rkv/resp.h"
#include "rkv/store.h"
#include "rkv/util_clock.h"
#include "rkv/util_str.h"

/* argv[0] is the command name, so the count of real arguments is argc - 1.
   min_args/max_args bound that count; max_args < 0 means no upper bound. */
typedef int (*cmd_handler)(store *s, const resp_request *req, rkv_buf *out);

typedef struct {
    const char *name;
    cmd_handler fn;
    int min_args;
    int max_args;
} cmd_spec;

static int slice_ieq(const rkv_slice *s, const char *name) {
    size_t n = strlen(name);
    if (s->len != n) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (tolower(s->data[i]) != tolower((unsigned char) name[i])) {
            return 0;
        }
    }
    return 1;
}

/* Glob match one pattern token against a single byte. Returns the number of
   pattern bytes the token spans and sets *matched. '*' is handled by the
   caller; every other token consumes exactly one string byte. */
static size_t match_token(const unsigned char *pat, size_t plen, size_t i, unsigned char ch,
                          int *matched) {
    if (pat[i] == '?') {
        *matched = 1;
        return 1;
    }
    if (pat[i] == '\\' && i + 1 < plen) {
        *matched = pat[i + 1] == ch;
        return 2;
    }
    if (pat[i] == '[') {
        size_t k = i + 1;
        int neg = 0;
        int found = 0;
        if (k < plen && pat[k] == '^') {
            neg = 1;
            k++;
        }
        while (k < plen && pat[k] != ']') {
            if (pat[k] == '\\' && k + 1 < plen) {
                found |= pat[k + 1] == ch;
                k += 2;
            } else if (k + 2 < plen && pat[k + 1] == '-' && pat[k + 2] != ']') {
                unsigned char lo = pat[k], hi = pat[k + 2];
                if (lo > hi) {
                    unsigned char t = lo;
                    lo = hi;
                    hi = t;
                }
                found |= ch >= lo && ch <= hi;
                k += 3;
            } else {
                found |= pat[k] == ch;
                k++;
            }
        }
        if (k < plen) {
            k++; /* consume the closing ']' */
        }
        *matched = neg ? !found : found;
        return k - i;
    }
    *matched = pat[i] == ch;
    return 1;
}

/* Backtracking glob matcher supporting '*', '?', '[...]' and '\' escapes,
   binary-safe over both pattern and string. */
static int glob_match(const unsigned char *pat, size_t plen, const unsigned char *str,
                      size_t slen) {
    size_t i = 0, j = 0;
    size_t star = (size_t) -1, mark = 0;

    while (j < slen) {
        if (i < plen && pat[i] == '*') {
            star = i++;
            mark = j;
        } else if (i < plen) {
            int matched = 0;
            size_t adv = match_token(pat, plen, i, str[j], &matched);
            if (matched) {
                i += adv;
                j++;
            } else if (star != (size_t) -1) {
                i = star + 1;
                j = ++mark;
            } else {
                return 0;
            }
        } else if (star != (size_t) -1) {
            i = star + 1;
            j = ++mark;
        } else {
            return 0;
        }
    }
    while (i < plen && pat[i] == '*') {
        i++;
    }
    return i == plen;
}

static int cmd_ping(store *s, const resp_request *req, rkv_buf *out) {
    (void) s;
    if (req->argc == 2) {
        resp_write_bulk(out, req->argv[1].data, req->argv[1].len);
    } else {
        resp_write_simple(out, "PONG");
    }
    return 0;
}

static int cmd_echo(store *s, const resp_request *req, rkv_buf *out) {
    (void) s;
    resp_write_bulk(out, req->argv[1].data, req->argv[1].len);
    return 0;
}

static int cmd_set(store *s, const resp_request *req, rkv_buf *out) {
    store_set(s, &req->argv[1], &req->argv[2]);
    resp_write_simple(out, "OK");
    return 0;
}

static int cmd_get(store *s, const resp_request *req, rkv_buf *out) {
    rkv_val *v;
    if (store_get(s, &req->argv[1], &v)) {
        resp_write_bulk(out, v->str.data, v->str.len);
    } else {
        resp_write_nil(out);
    }
    return 0;
}

static int cmd_del(store *s, const resp_request *req, rkv_buf *out) {
    int64_t deleted = 0;
    for (int i = 1; i < req->argc; i++) {
        deleted += store_del(s, &req->argv[i]);
    }
    resp_write_int(out, deleted);
    return 0;
}

static int cmd_exists(store *s, const resp_request *req, rkv_buf *out) {
    int64_t found = 0;
    for (int i = 1; i < req->argc; i++) {
        found += store_exists(s, &req->argv[i]);
    }
    resp_write_int(out, found);
    return 0;
}

static int incr_by(store *s, const rkv_slice *key, int64_t delta, rkv_buf *out) {
    int64_t cur = 0;
    int64_t keep_ttl = RKV_EXPIRE_NONE;
    rkv_val *v;
    if (store_get(s, key, &v)) {
        if (rkv_str_to_i64((const char *) v->str.data, v->str.len, &cur) < 0) {
            resp_write_error(out, "ERR value is not an integer or out of range");
            return 0;
        }
        keep_ttl = v->expire_at;
    }

    if ((delta > 0 && cur > INT64_MAX - delta) || (delta < 0 && cur < INT64_MIN - delta)) {
        resp_write_error(out, "ERR increment or decrement would overflow");
        return 0;
    }

    int64_t res = cur + delta;
    char buf[24];
    int n = rkv_i64_to_str(res, buf, sizeof buf);
    rkv_str nv = {.data = (unsigned char *) buf, .len = (size_t) n};
    store_set(s, key, &nv);
    if (keep_ttl != RKV_EXPIRE_NONE) {
        store_expire(s, key, keep_ttl); /* INCR keeps the key's TTL */
    }
    resp_write_int(out, res);
    return 0;
}

static int cmd_incr(store *s, const resp_request *req, rkv_buf *out) {
    return incr_by(s, &req->argv[1], 1, out);
}

static int cmd_decr(store *s, const resp_request *req, rkv_buf *out) {
    return incr_by(s, &req->argv[1], -1, out);
}

typedef struct {
    const rkv_slice *pat;
    rkv_buf *out;
    int64_t count;
    int emit;
} keys_ctx;

static void keys_cb(const rkv_str *key, rkv_val *val, void *ctx) {
    keys_ctx *k = ctx;
    if (store_expired(val)) {
        return;
    }
    if (!glob_match(k->pat->data, k->pat->len, key->data, key->len)) {
        return;
    }
    k->count++;
    if (k->emit) {
        resp_write_bulk(k->out, key->data, key->len);
    }
}

static int cmd_keys(store *s, const resp_request *req, rkv_buf *out) {
    keys_ctx k = {.pat = &req->argv[1], .out = out, .count = 0, .emit = 0};
    store_iterate(s, keys_cb, &k);
    resp_write_array_header(out, k.count);
    k.emit = 1;
    store_iterate(s, keys_cb, &k);
    return 0;
}

static int cmd_dbsize(store *s, const resp_request *req, rkv_buf *out) {
    (void) req;
    resp_write_int(out, (int64_t) store_size(s));
    return 0;
}

static int cmd_flushdb(store *s, const resp_request *req, rkv_buf *out) {
    (void) req;
    store_flush(s);
    resp_write_simple(out, "OK");
    return 0;
}

static int cmd_expire(store *s, const resp_request *req, rkv_buf *out) {
    int64_t secs;
    if (rkv_str_to_i64((const char *) req->argv[2].data, req->argv[2].len, &secs) < 0) {
        resp_write_error(out, "ERR value is not an integer or out of range");
        return 0;
    }
    if (secs <= 0) {
        resp_write_int(out, store_del(s, &req->argv[1]));
        return 0;
    }

    int64_t now = rkv_now_ms();
    int64_t when = secs > (INT64_MAX - now) / 1000 ? INT64_MAX : now + secs * 1000;
    resp_write_int(out, store_expire(s, &req->argv[1], when));
    return 0;
}

static int cmd_ttl(store *s, const resp_request *req, rkv_buf *out) {
    int64_t ms = store_ttl_ms(s, &req->argv[1]);
    resp_write_int(out, ms < 0 ? ms : (ms + 500) / 1000);
    return 0;
}

static int cmd_persist(store *s, const resp_request *req, rkv_buf *out) {
    resp_write_int(out, store_persist(s, &req->argv[1]));
    return 0;
}

static int cmd_quit(store *s, const resp_request *req, rkv_buf *out) {
    (void) s;
    (void) req;
    resp_write_simple(out, "OK");
    return 1;
}

static const cmd_spec commands[] = {
    {"PING", cmd_ping, 0, 1},       {"ECHO", cmd_echo, 1, 1},
    {"SET", cmd_set, 2, 2},         {"GET", cmd_get, 1, 1},
    {"DEL", cmd_del, 1, -1},        {"EXISTS", cmd_exists, 1, -1},
    {"INCR", cmd_incr, 1, 1},       {"DECR", cmd_decr, 1, 1},
    {"KEYS", cmd_keys, 1, 1},       {"DBSIZE", cmd_dbsize, 0, 0},
    {"FLUSHDB", cmd_flushdb, 0, 0}, {"EXPIRE", cmd_expire, 2, 2},
    {"TTL", cmd_ttl, 1, 1},         {"PERSIST", cmd_persist, 1, 1},
    {"QUIT", cmd_quit, 0, 0},
};

#define NUM_COMMANDS ((int) (sizeof commands / sizeof commands[0]))

/* COMMAND lives outside the table so it can report the table's own size. */
static int cmd_command(store *s, const resp_request *req, rkv_buf *out) {
    (void) s;
    if (req->argc >= 2 && slice_ieq(&req->argv[1], "COUNT")) {
        resp_write_int(out, NUM_COMMANDS + 1);
        return 0;
    }
    resp_write_array_header(out, 0);
    return 0;
}

static int reply_error(rkv_buf *out, const char *prefix, const rkv_slice *name) {
    char msg[128];
    int cap = name->len > 64 ? 64 : (int) name->len;
    snprintf(msg, sizeof msg, "%s'%.*s'", prefix, cap, (const char *) name->data);
    resp_write_error(out, msg);
    return 0;
}

int rkv_command_exec(store *s, const resp_request *req, rkv_buf *out) {
    if (req->argc < 1) {
        return 0;
    }
    const rkv_slice *name = &req->argv[0];

    if (slice_ieq(name, "COMMAND")) {
        return cmd_command(s, req, out);
    }

    for (int i = 0; i < NUM_COMMANDS; i++) {
        if (!slice_ieq(name, commands[i].name)) {
            continue;
        }
        int args = req->argc - 1;
        const cmd_spec *c = &commands[i];
        if (args < c->min_args || (c->max_args >= 0 && args > c->max_args)) {
            return reply_error(out, "ERR wrong number of arguments for ", name);
        }
        return c->fn(s, req, out);
    }

    return reply_error(out, "ERR unknown command ", name);
}
