#include "cmd.h"

#include <ctype.h>
#include <string.h>

static void reply_status(buf *out, const char *s) { buf_printf(out, "+%s\r\n", s); }
static void reply_error(buf *out, const char *s) { buf_printf(out, "-%s\r\n", s); }
static void reply_int(buf *out, long long v) { buf_printf(out, ":%lld\r\n", v); }
static void reply_null(buf *out) { buf_append(out, "$-1\r\n", 5); }

static void reply_bulk(buf *out, const char *p, size_t n) {
    buf_printf(out, "$%zu\r\n", n);
    buf_append(out, p, n);
    buf_append(out, "\r\n", 2);
}

typedef void (*cmd_fn)(dict *db, const request *req, buf *out);

struct command {
    const char *name;
    int arity;
    cmd_fn fn;
};

static void cmd_ping(dict *db, const request *req, buf *out) {
    (void)db;
    if (req->argc == 1) reply_status(out, "PONG");
    else if (req->argc == 2) reply_bulk(out, req->argv[1], req->argl[1]);
    else reply_error(out, "ERR wrong number of arguments for 'ping' command");
}

static void cmd_echo(dict *db, const request *req, buf *out) {
    (void)db;
    reply_bulk(out, req->argv[1], req->argl[1]);
}

static void cmd_get(dict *db, const request *req, buf *out) {
    size_t n;
    const char *v = dict_get(db, req->argv[1], req->argl[1], &n);
    if (v) reply_bulk(out, v, n);
    else reply_null(out);
}

static void cmd_set(dict *db, const request *req, buf *out) {
    if (dict_set(db, req->argv[1], req->argl[1], req->argv[2], req->argl[2]) < 0)
        reply_error(out, "ERR out of memory");
    else
        reply_status(out, "OK");
}

static void cmd_del(dict *db, const request *req, buf *out) {
    long long n = 0;
    for (size_t i = 1; i < req->argc; i++) n += dict_del(db, req->argv[i], req->argl[i]);
    reply_int(out, n);
}

static void cmd_exists(dict *db, const request *req, buf *out) {
    long long n = 0;
    for (size_t i = 1; i < req->argc; i++)
        n += dict_get(db, req->argv[i], req->argl[i], NULL) != NULL;
    reply_int(out, n);
}

static void cmd_dbsize(dict *db, const request *req, buf *out) {
    (void)req;
    reply_int(out, (long long)dict_size(db));
}

static void cmd_flushall(dict *db, const request *req, buf *out) {
    (void)req;
    dict_clear(db);
    reply_status(out, "OK");
}

static void cmd_command(dict *db, const request *req, buf *out) {
    (void)db;
    (void)req;
    buf_append(out, "*0\r\n", 4);
}

static const struct command commands[] = {
    {"ping", -1, cmd_ping},
    {"echo", 2, cmd_echo},
    {"get", 2, cmd_get},
    {"set", 3, cmd_set},
    {"del", -2, cmd_del},
    {"exists", -2, cmd_exists},
    {"dbsize", 1, cmd_dbsize},
    {"flushall", 1, cmd_flushall},
    {"command", -1, cmd_command},
};

static int name_eq(const char *name, const char *p, size_t n) {
    if (strlen(name) != n) return 0;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)p[i]) != name[i]) return 0;
    return 1;
}

enum cmd_result cmd_exec(dict *db, const request *req, buf *out) {
    if (req->argc == 0) return CMD_OK;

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
        c->fn(db, req, out);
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
