#include "cmd.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "aof.h"
#include "dict.h"
#include "util.h"

#define MAX_STRING_SIZE (512u * 1024 * 1024)
#define EXPIRE_SCAN_BUCKETS 1024

static void reply_status(buf *out, const char *s) { buf_printf(out, "+%s\r\n", s); }
static void reply_error(buf *out, const char *s) { buf_printf(out, "-%s\r\n", s); }
static void reply_int(buf *out, long long v) { buf_printf(out, ":%lld\r\n", v); }
static void reply_null(buf *out) { buf_append(out, "$-1\r\n", 5); }

static void reply_bulk(buf *out, const char *p, size_t n) {
    buf_printf(out, "$%zu\r\n", n);
    buf_append(out, p, n);
    buf_append(out, "\r\n", 2);
}

static const char ERR_NOT_INT[] = "ERR value is not an integer or out of range";
static const char ERR_SYNTAX[] = "ERR syntax error";
static const char ERR_OOM[] = "ERR out of memory";

static int arg_is(const request *req, size_t i, const char *word) {
    size_t n = strlen(word);
    if (req->argl[i] != n) return 0;
    for (size_t j = 0; j < n; j++)
        if (tolower((unsigned char)req->argv[i][j]) != word[j]) return 0;
    return 1;
}

static void propagate(struct server *s, size_t argc, const char *const *argv,
                      const size_t *argl) {
    if (s->aof && !s->loading) aof_feed(s->aof, argc, argv, argl);
}

static void propagate_req(struct server *s, const request *req) {
    propagate(s, req->argc, req->argv, req->argl);
}

static void propagate_del(struct server *s, const char *key, size_t klen) {
    const char *argv[] = {"DEL", key};
    size_t argl[] = {3, klen};
    propagate(s, 2, argv, argl);
}

static void propagate_pexpireat(struct server *s, const char *key, size_t klen, int64_t at) {
    char num[32];
    int n = snprintf(num, sizeof(num), "%lld", (long long)at);
    const char *argv[] = {"PEXPIREAT", key, num};
    size_t argl[] = {9, klen, (size_t)n};
    propagate(s, 3, argv, argl);
}

static void expire_if_needed(struct server *s, const char *key, size_t klen) {
    if (s->loading) return;
    int64_t at = dict_get_expire(s->db, key, klen);
    if (at <= 0 || at > s->now) return;
    dict_del(s->db, key, klen);
    s->expired_keys++;
}

static const char *lookup(struct server *s, const char *key, size_t klen, size_t *vlen) {
    expire_if_needed(s, key, klen);
    return dict_get(s->db, key, klen, vlen);
}

static int to_abs_ms(struct server *s, long long v, long long unit, int absolute, int64_t *at) {
    if (v > LLONG_MAX / unit || v < LLONG_MIN / unit) return -1;
    long long ms = v * unit;
    if (!absolute) {
        if (ms > 0 && ms > INT64_MAX - s->now) return -1;
        ms += s->now;
    }
    *at = ms;
    return 0;
}

static void cmd_ping(struct server *s, const request *req, buf *out) {
    (void)s;
    if (req->argc == 1) reply_status(out, "PONG");
    else if (req->argc == 2) reply_bulk(out, req->argv[1], req->argl[1]);
    else reply_error(out, "ERR wrong number of arguments for 'ping' command");
}

static void cmd_echo(struct server *s, const request *req, buf *out) {
    (void)s;
    reply_bulk(out, req->argv[1], req->argl[1]);
}

static void cmd_command(struct server *s, const request *req, buf *out) {
    (void)s;
    (void)req;
    buf_append(out, "*0\r\n", 4);
}

static void cmd_config(struct server *s, const request *req, buf *out) {
    (void)s;
    if (arg_is(req, 1, "get")) buf_append(out, "*0\r\n", 4);
    else reply_error(out, "ERR only CONFIG GET is supported");
}

static void cmd_dbsize(struct server *s, const request *req, buf *out) {
    (void)req;
    reply_int(out, (long long)dict_size(s->db));
}

static void cmd_flushall(struct server *s, const request *req, buf *out) {
    dict_clear(s->db);
    propagate_req(s, req);
    reply_status(out, "OK");
}

static void cmd_bgrewriteaof(struct server *s, const request *req, buf *out) {
    (void)req;
    if (!s->aof) {
        reply_error(out, "ERR append only file is not enabled");
        return;
    }
    switch (aof_rewrite_start(s->aof, s->db, s->now)) {
    case 0: reply_status(out, "Background append only file rewriting started"); break;
    case 1: reply_error(out, "ERR Background append only file rewriting already in progress"); break;
    default: reply_error(out, "ERR could not start the rewrite, see the server log"); break;
    }
}

static void cmd_info(struct server *s, const request *req, buf *out) {
    (void)req;
    buf body = {0};
    buf_printf(&body,
               "# Server\r\n"
               "slatekv_version:%s\r\n"
               "process_id:%ld\r\n"
               "tcp_port:%s\r\n"
               "uptime_in_seconds:%lld\r\n"
               "\r\n# Clients\r\n"
               "connected_clients:%zu\r\n"
               "\r\n# Stats\r\n"
               "total_connections_received:%llu\r\n"
               "total_commands_processed:%llu\r\n"
               "expired_keys:%llu\r\n"
               "\r\n# Persistence\r\n",
               SLATEKV_VERSION, (long)getpid(), s->port,
               (long long)((s->now - s->start_ms) / 1000), s->clients,
               (unsigned long long)s->total_connections,
               (unsigned long long)s->total_commands, (unsigned long long)s->expired_keys);
    if (s->aof) aof_info(s->aof, &body);
    else buf_printf(&body, "aof_enabled:0\r\n");
    buf_printf(&body, "\r\n# Keyspace\r\n");
    if (dict_size(s->db) > 0)
        buf_printf(&body, "db0:keys=%zu,expires=%zu\r\n", dict_size(s->db),
                   dict_expires(s->db));
    reply_bulk(out, body.p, body.len);
    buf_free(&body);
}

static void cmd_get(struct server *s, const request *req, buf *out) {
    size_t n;
    const char *v = lookup(s, req->argv[1], req->argl[1], &n);
    if (v) reply_bulk(out, v, n);
    else reply_null(out);
}

static void cmd_set(struct server *s, const request *req, buf *out) {
    int nx = 0, xx = 0, get = 0, keepttl = 0, has_expire = 0;
    int64_t at = 0;

    for (size_t i = 3; i < req->argc; i++) {
        long long unit = 0;
        int absolute = 0;
        if (arg_is(req, i, "nx")) nx = 1;
        else if (arg_is(req, i, "xx")) xx = 1;
        else if (arg_is(req, i, "get")) get = 1;
        else if (arg_is(req, i, "keepttl")) keepttl = 1;
        else if (arg_is(req, i, "ex")) unit = 1000;
        else if (arg_is(req, i, "px")) unit = 1;
        else if (arg_is(req, i, "exat")) unit = 1000, absolute = 1;
        else if (arg_is(req, i, "pxat")) unit = 1, absolute = 1;
        else {
            reply_error(out, ERR_SYNTAX);
            return;
        }
        if (unit) {
            long long v;
            if (has_expire || i + 1 >= req->argc) {
                reply_error(out, ERR_SYNTAX);
                return;
            }
            if (parse_ll(req->argv[i + 1], req->argl[i + 1], &v) < 0) {
                reply_error(out, ERR_NOT_INT);
                return;
            }
            if (v <= 0 || to_abs_ms(s, v, unit, absolute, &at) < 0) {
                reply_error(out, "ERR invalid expire time in 'set' command");
                return;
            }
            has_expire = 1;
            i++;
        }
    }
    if ((nx && xx) || (keepttl && has_expire)) {
        reply_error(out, ERR_SYNTAX);
        return;
    }

    const char *key = req->argv[1], *val = req->argv[2];
    size_t klen = req->argl[1], vlen = req->argl[2];
    size_t old_len;
    const char *old = lookup(s, key, klen, &old_len);
    size_t mark = out->len;

    if (get) {
        if (old) reply_bulk(out, old, old_len);
        else reply_null(out);
    }
    if ((nx && old) || (xx && !old)) {
        if (!get) reply_null(out);
        return;
    }

    int rc = keepttl ? dict_set_keepttl(s->db, key, klen, val, vlen)
                     : dict_set(s->db, key, klen, val, vlen);
    if (rc < 0) {
        out->len = mark;
        reply_error(out, ERR_OOM);
        return;
    }
    if (has_expire) dict_set_expire(s->db, key, klen, at);

    if (keepttl) {
        const char *argv[] = {"SET", key, val, "KEEPTTL"};
        size_t argl[] = {3, klen, vlen, 7};
        propagate(s, 4, argv, argl);
    } else {
        const char *argv[] = {"SET", key, val};
        size_t argl[] = {3, klen, vlen};
        propagate(s, 3, argv, argl);
    }
    if (has_expire) propagate_pexpireat(s, key, klen, at);

    if (!get) reply_status(out, "OK");
}

static void cmd_getdel(struct server *s, const request *req, buf *out) {
    size_t n;
    const char *v = lookup(s, req->argv[1], req->argl[1], &n);
    if (!v) {
        reply_null(out);
        return;
    }
    reply_bulk(out, v, n);
    dict_del(s->db, req->argv[1], req->argl[1]);
    propagate_del(s, req->argv[1], req->argl[1]);
}

static void cmd_mget(struct server *s, const request *req, buf *out) {
    buf_printf(out, "*%zu\r\n", req->argc - 1);
    for (size_t i = 1; i < req->argc; i++) {
        size_t n;
        const char *v = lookup(s, req->argv[i], req->argl[i], &n);
        if (v) reply_bulk(out, v, n);
        else reply_null(out);
    }
}

static void cmd_mset(struct server *s, const request *req, buf *out) {
    if (req->argc % 2 == 0) {
        reply_error(out, "ERR wrong number of arguments for 'mset' command");
        return;
    }
    for (size_t i = 1; i < req->argc; i += 2) {
        if (dict_set(s->db, req->argv[i], req->argl[i], req->argv[i + 1], req->argl[i + 1]) < 0) {
            for (size_t j = 1; j < i; j += 2) {
                const char *argv[] = {"SET", req->argv[j], req->argv[j + 1]};
                size_t argl[] = {3, req->argl[j], req->argl[j + 1]};
                propagate(s, 3, argv, argl);
            }
            reply_error(out, ERR_OOM);
            return;
        }
    }
    propagate_req(s, req);
    reply_status(out, "OK");
}

static void incr_by(struct server *s, const request *req, buf *out, long long delta) {
    size_t n;
    long long cur = 0;
    const char *v = lookup(s, req->argv[1], req->argl[1], &n);
    if (v && parse_ll(v, n, &cur) < 0) {
        reply_error(out, ERR_NOT_INT);
        return;
    }
    if ((delta > 0 && cur > LLONG_MAX - delta) || (delta < 0 && cur < LLONG_MIN - delta)) {
        reply_error(out, "ERR increment or decrement would overflow");
        return;
    }
    cur += delta;
    char num[32];
    int len = snprintf(num, sizeof(num), "%lld", cur);
    if (dict_set_keepttl(s->db, req->argv[1], req->argl[1], num, (size_t)len) < 0) {
        reply_error(out, ERR_OOM);
        return;
    }
    propagate_req(s, req);
    reply_int(out, cur);
}

static void cmd_incr(struct server *s, const request *req, buf *out) { incr_by(s, req, out, 1); }
static void cmd_decr(struct server *s, const request *req, buf *out) { incr_by(s, req, out, -1); }

static void cmd_incrby(struct server *s, const request *req, buf *out) {
    long long d;
    if (parse_ll(req->argv[2], req->argl[2], &d) < 0) reply_error(out, ERR_NOT_INT);
    else incr_by(s, req, out, d);
}

static void cmd_decrby(struct server *s, const request *req, buf *out) {
    long long d;
    if (parse_ll(req->argv[2], req->argl[2], &d) < 0 || d == LLONG_MIN) reply_error(out, ERR_NOT_INT);
    else incr_by(s, req, out, -d);
}

static void cmd_append(struct server *s, const request *req, buf *out) {
    size_t n = 0;
    const char *v = lookup(s, req->argv[1], req->argl[1], &n);
    size_t add = req->argl[2];
    if (!v) n = 0;
    if (add > MAX_STRING_SIZE || n > MAX_STRING_SIZE - add) {
        reply_error(out, "ERR string exceeds maximum allowed size (512MB)");
        return;
    }
    char *joined = malloc(n + add + 1);
    if (!joined) {
        reply_error(out, ERR_OOM);
        return;
    }
    if (n) memcpy(joined, v, n);
    memcpy(joined + n, req->argv[2], add);
    int rc = dict_set_keepttl(s->db, req->argv[1], req->argl[1], joined, n + add);
    free(joined);
    if (rc < 0) {
        reply_error(out, ERR_OOM);
        return;
    }
    propagate_req(s, req);
    reply_int(out, (long long)(n + add));
}

static void cmd_strlen(struct server *s, const request *req, buf *out) {
    size_t n = 0;
    const char *v = lookup(s, req->argv[1], req->argl[1], &n);
    reply_int(out, v ? (long long)n : 0);
}

static void cmd_del(struct server *s, const request *req, buf *out) {
    long long n = 0;
    for (size_t i = 1; i < req->argc; i++) {
        expire_if_needed(s, req->argv[i], req->argl[i]);
        n += dict_del(s->db, req->argv[i], req->argl[i]);
    }
    if (n > 0) propagate_req(s, req);
    reply_int(out, n);
}

static void cmd_exists(struct server *s, const request *req, buf *out) {
    long long n = 0;
    for (size_t i = 1; i < req->argc; i++)
        n += lookup(s, req->argv[i], req->argl[i], NULL) != NULL;
    reply_int(out, n);
}

static void cmd_type(struct server *s, const request *req, buf *out) {
    reply_status(out, lookup(s, req->argv[1], req->argl[1], NULL) ? "string" : "none");
}

struct keys_ctx {
    struct server *s;
    const char *pat;
    size_t plen;
    buf body;
    size_t count;
};

static void keys_visit(void *ctx, const char *key, size_t klen, const char *val, size_t vlen,
                       int64_t expire_at) {
    (void)val;
    (void)vlen;
    struct keys_ctx *kc = ctx;
    if (expire_at && expire_at <= kc->s->now) return;
    if (!glob_match(kc->pat, kc->plen, key, klen)) return;
    reply_bulk(&kc->body, key, klen);
    kc->count++;
}

static void cmd_keys(struct server *s, const request *req, buf *out) {
    struct keys_ctx kc = {s, req->argv[1], req->argl[1], {0}, 0};
    dict_foreach(s->db, keys_visit, &kc);
    buf_printf(out, "*%zu\r\n", kc.count);
    buf_append(out, kc.body.p, kc.body.len);
    buf_free(&kc.body);
}

static void cmd_rename(struct server *s, const request *req, buf *out) {
    const char *src = req->argv[1], *dst = req->argv[2];
    size_t slen = req->argl[1], dlen = req->argl[2];
    size_t vlen;
    const char *v = lookup(s, src, slen, &vlen);
    if (!v) {
        reply_error(out, "ERR no such key");
        return;
    }
    if (slen == dlen && memcmp(src, dst, slen) == 0) {
        reply_status(out, "OK");
        return;
    }
    int64_t at = dict_get_expire(s->db, src, slen);
    if (dict_set(s->db, dst, dlen, v, vlen) < 0) {
        reply_error(out, ERR_OOM);
        return;
    }
    if (at > 0) dict_set_expire(s->db, dst, dlen, at);
    dict_del(s->db, src, slen);
    propagate_req(s, req);
    reply_status(out, "OK");
}

static void expire_generic(struct server *s, const request *req, buf *out, long long unit,
                           int absolute) {
    long long v;
    int64_t at;
    if (parse_ll(req->argv[2], req->argl[2], &v) < 0) {
        reply_error(out, ERR_NOT_INT);
        return;
    }
    if (to_abs_ms(s, v, unit, absolute, &at) < 0) {
        buf_printf(out, "-ERR invalid expire time in '%.*s' command\r\n", (int)req->argl[0],
                   req->argv[0]);
        return;
    }
    const char *key = req->argv[1];
    size_t klen = req->argl[1];
    if (!lookup(s, key, klen, NULL)) {
        reply_int(out, 0);
        return;
    }
    if (at <= s->now && !s->loading) {
        dict_del(s->db, key, klen);
        propagate_del(s, key, klen);
    } else {
        dict_set_expire(s->db, key, klen, at > 0 ? at : 1);
        propagate_pexpireat(s, key, klen, at > 0 ? at : 1);
    }
    reply_int(out, 1);
}

static void cmd_expire(struct server *s, const request *req, buf *out) { expire_generic(s, req, out, 1000, 0); }
static void cmd_pexpire(struct server *s, const request *req, buf *out) { expire_generic(s, req, out, 1, 0); }
static void cmd_expireat(struct server *s, const request *req, buf *out) { expire_generic(s, req, out, 1000, 1); }
static void cmd_pexpireat(struct server *s, const request *req, buf *out) { expire_generic(s, req, out, 1, 1); }

static void ttl_generic(struct server *s, const request *req, buf *out, int ms) {
    if (!lookup(s, req->argv[1], req->argl[1], NULL)) {
        reply_int(out, -2);
        return;
    }
    int64_t at = dict_get_expire(s->db, req->argv[1], req->argl[1]);
    if (at == 0) {
        reply_int(out, -1);
        return;
    }
    int64_t left = at - s->now;
    if (left < 0) left = 0;
    reply_int(out, ms ? left : (left + 500) / 1000);
}

static void cmd_ttl(struct server *s, const request *req, buf *out) { ttl_generic(s, req, out, 0); }
static void cmd_pttl(struct server *s, const request *req, buf *out) { ttl_generic(s, req, out, 1); }

static void cmd_persist(struct server *s, const request *req, buf *out) {
    if (!lookup(s, req->argv[1], req->argl[1], NULL) ||
        dict_get_expire(s->db, req->argv[1], req->argl[1]) == 0) {
        reply_int(out, 0);
        return;
    }
    dict_set_expire(s->db, req->argv[1], req->argl[1], 0);
    propagate_req(s, req);
    reply_int(out, 1);
}

#define CMD_WRITE 1

typedef void (*cmd_fn)(struct server *s, const request *req, buf *out);

struct command {
    const char *name;
    int arity;
    int flags;
    cmd_fn fn;
};

static const struct command commands[] = {
    {"get", 2, 0, cmd_get},
    {"set", -3, CMD_WRITE, cmd_set},
    {"del", -2, CMD_WRITE, cmd_del},
    {"exists", -2, 0, cmd_exists},
    {"incr", 2, CMD_WRITE, cmd_incr},
    {"decr", 2, CMD_WRITE, cmd_decr},
    {"incrby", 3, CMD_WRITE, cmd_incrby},
    {"decrby", 3, CMD_WRITE, cmd_decrby},
    {"mget", -2, 0, cmd_mget},
    {"mset", -3, CMD_WRITE, cmd_mset},
    {"getdel", 2, CMD_WRITE, cmd_getdel},
    {"append", 3, CMD_WRITE, cmd_append},
    {"strlen", 2, 0, cmd_strlen},
    {"expire", 3, CMD_WRITE, cmd_expire},
    {"pexpire", 3, CMD_WRITE, cmd_pexpire},
    {"expireat", 3, CMD_WRITE, cmd_expireat},
    {"pexpireat", 3, CMD_WRITE, cmd_pexpireat},
    {"ttl", 2, 0, cmd_ttl},
    {"pttl", 2, 0, cmd_pttl},
    {"persist", 2, CMD_WRITE, cmd_persist},
    {"type", 2, 0, cmd_type},
    {"keys", 2, 0, cmd_keys},
    {"rename", 3, CMD_WRITE, cmd_rename},
    {"unlink", -2, CMD_WRITE, cmd_del},
    {"dbsize", 1, 0, cmd_dbsize},
    {"flushall", 1, CMD_WRITE, cmd_flushall},
    {"flushdb", 1, CMD_WRITE, cmd_flushall},
    {"ping", -1, 0, cmd_ping},
    {"echo", 2, 0, cmd_echo},
    {"info", -1, 0, cmd_info},
    {"bgrewriteaof", 1, 0, cmd_bgrewriteaof},
    {"command", -1, 0, cmd_command},
    {"config", -2, 0, cmd_config},
};

static int name_eq(const char *name, const char *p, size_t n) {
    if (strlen(name) != n) return 0;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)p[i]) != name[i]) return 0;
    return 1;
}

enum cmd_result cmd_exec(struct server *s, const request *req, buf *out) {
    if (req->argc == 0) return CMD_OK;
    s->total_commands++;

    if (name_eq("quit", req->argv[0], req->argl[0])) {
        reply_status(out, "OK");
        return CMD_CLOSE;
    }

    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        const struct command *c = &commands[i];
        if (!name_eq(c->name, req->argv[0], req->argl[0])) continue;
        int argc = (int)req->argc;
        if ((c->arity > 0 && argc != c->arity) || (c->arity < 0 && argc < -c->arity)) {
            buf_printf(out, "-ERR wrong number of arguments for '%s' command\r\n", c->name);
            return CMD_OK;
        }
        if ((c->flags & CMD_WRITE) && s->aof && !s->loading && aof_write_error(s->aof)) {
            reply_error(out, "MISCONF Errors writing to the AOF file, writes are disabled "
                             "until it recovers");
            return CMD_OK;
        }
        c->fn(s, req, out);
        return CMD_OK;
    }

    char name[32];
    size_t n = req->argl[0] < sizeof(name) - 1 ? req->argl[0] : sizeof(name) - 1;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)req->argv[0][i];
        name[i] = isprint(ch) ? (char)ch : '?';
    }
    name[n] = '\0';
    buf_printf(out, "-ERR unknown command '%s'\r\n", name);
    return CMD_OK;
}

void cmd_active_expire(struct server *s) {
    if (dict_expires(s->db) == 0) return;
    s->expired_keys += dict_expire_scan(s->db, &s->expire_cursor, EXPIRE_SCAN_BUCKETS, s->now);
}
