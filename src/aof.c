#include "aof.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cmd.h"
#include "proto.h"
#include "util.h"

#define AOF_AUTO_REWRITE_MIN (64LL * 1024 * 1024)
#define LOAD_CHUNK (1 << 20)

struct aof {
    char *path;
    char *tmp_path;
    int fd;
    enum aof_fsync policy;

    buf pending;
    int need_fsync;
    int64_t last_fsync;
    int write_err;
    long long size;
    long long base_size;

    pid_t child;
    buf rewrite_buf;
    int last_rewrite_ok;
};

static void encode_command(buf *b, size_t argc, const char *const *argv, const size_t *argl) {
    buf_printf(b, "*%zu\r\n", argc);
    for (size_t i = 0; i < argc; i++) {
        buf_printf(b, "$%zu\r\n", argl[i]);
        buf_append(b, argv[i], argl[i]);
        buf_append(b, "\r\n", 2);
    }
}

static int write_all(int fd, const char *p, size_t n) {
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void fsync_parent_dir(const char *path) {
    const char *slash = strrchr(path, '/');
    char dir[4096];
    if (!slash) {
        strcpy(dir, ".");
    } else {
        size_t n = (size_t)(slash - path);
        if (n == 0) n = 1;
        if (n >= sizeof(dir)) return;
        memcpy(dir, path, n);
        dir[n] = '\0';
    }
    int fd = open(dir, O_RDONLY);
    if (fd < 0) return;
    fsync(fd);
    close(fd);
}

enum aof_fsync aof_parse_policy(const char *s, int *ok) {
    *ok = 1;
    if (strcmp(s, "always") == 0) return AOF_FSYNC_ALWAYS;
    if (strcmp(s, "everysec") == 0) return AOF_FSYNC_EVERYSEC;
    if (strcmp(s, "no") == 0) return AOF_FSYNC_NO;
    *ok = 0;
    return AOF_FSYNC_EVERYSEC;
}

static const char *policy_name(enum aof_fsync p) {
    switch (p) {
    case AOF_FSYNC_ALWAYS: return "always";
    case AOF_FSYNC_EVERYSEC: return "everysec";
    default: return "no";
    }
}

struct aof *aof_open(const char *path, enum aof_fsync policy) {
    struct aof *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    size_t plen = strlen(path);
    a->path = malloc(plen + 1);
    a->tmp_path = malloc(plen + sizeof(".rewrite"));
    if (!a->path || !a->tmp_path) goto fail;
    memcpy(a->path, path, plen + 1);
    memcpy(a->tmp_path, path, plen);
    memcpy(a->tmp_path + plen, ".rewrite", sizeof(".rewrite"));

    a->fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (a->fd < 0) {
        log_msg("cannot open AOF %s: %s", path, strerror(errno));
        goto fail;
    }
    struct stat st;
    if (fstat(a->fd, &st) == 0) a->size = a->base_size = (long long)st.st_size;
    a->policy = policy;
    a->last_fsync = now_ms();
    a->last_rewrite_ok = 1;
    return a;

fail:
    free(a->path);
    free(a->tmp_path);
    free(a);
    return NULL;
}

void aof_feed(struct aof *a, size_t argc, const char *const *argv, const size_t *argl) {
    size_t before = a->pending.len;
    encode_command(&a->pending, argc, argv, argl);
    if (a->child) encode_command(&a->rewrite_buf, argc, argv, argl);
    if (a->pending.len == before) a->write_err = ENOMEM;
}

int aof_flush(struct aof *a, int64_t now) {
    if (a->pending.len > 0) {
        while (a->pending.len > 0) {
            ssize_t n = write(a->fd, a->pending.p, a->pending.len);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (a->write_err != errno)
                    log_msg("error writing to the AOF: %s", strerror(errno));
                a->write_err = errno;
                return -1;
            }
            buf_consume(&a->pending, (size_t)n);
            a->size += n;
        }
        a->need_fsync = 1;
        if (a->write_err) log_msg("AOF writes are working again");
        a->write_err = 0;
    }
    if (a->policy == AOF_FSYNC_ALWAYS && a->need_fsync) {
        if (fsync(a->fd) < 0) {
            a->write_err = errno;
            log_msg("error fsyncing the AOF: %s", strerror(errno));
            return -1;
        }
        a->need_fsync = 0;
        a->last_fsync = now;
    }
    return 0;
}

struct snapshot_ctx {
    FILE *f;
    int64_t now;
};

static void write_record(FILE *f, int nargs, const char *const *argv, const size_t *argl) {
    fprintf(f, "*%d\r\n", nargs);
    for (int i = 0; i < nargs; i++) {
        fprintf(f, "$%zu\r\n", argl[i]);
        fwrite(argv[i], 1, argl[i], f);
        fwrite("\r\n", 1, 2, f);
    }
}

static void snapshot_visit(void *ctx, const char *key, size_t klen, const char *val,
                           size_t vlen, int64_t expire_at) {
    struct snapshot_ctx *sc = ctx;
    if (expire_at && expire_at <= sc->now) return;

    const char *set_argv[] = {"SET", key, val};
    size_t set_argl[] = {3, klen, vlen};
    write_record(sc->f, 3, set_argv, set_argl);

    if (expire_at) {
        char at[32];
        int n = snprintf(at, sizeof(at), "%lld", (long long)expire_at);
        const char *exp_argv[] = {"PEXPIREAT", key, at};
        size_t exp_argl[] = {9, klen, (size_t)n};
        write_record(sc->f, 3, exp_argv, exp_argl);
    }
}

static int write_snapshot(const char *tmp_path, const dict *db, int64_t now) {
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        return -1;
    }
    static char iobuf[1 << 20];
    setvbuf(f, iobuf, _IOFBF, sizeof(iobuf));

    struct snapshot_ctx sc = {f, now};
    dict_foreach(db, snapshot_visit, &sc);

    int rc = (fflush(f) == 0 && !ferror(f) && fsync(fd) == 0) ? 0 : -1;
    if (fclose(f) != 0) rc = -1;
    return rc;
}

int aof_rewrite_start(struct aof *a, const dict *db, int64_t now) {
    if (a->child) return 1;
    a->rewrite_buf.len = 0;

    pid_t pid = fork();
    if (pid < 0) {
        log_msg("cannot fork for AOF rewrite: %s", strerror(errno));
        a->last_rewrite_ok = 0;
        return -1;
    }
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        _exit(write_snapshot(a->tmp_path, db, now) == 0 ? 0 : 1);
    }
    a->child = pid;
    log_msg("AOF rewrite started by pid %ld", (long)pid);
    return 0;
}

static void rewrite_abort(struct aof *a, const char *why) {
    log_msg("AOF rewrite failed: %s", why);
    unlink(a->tmp_path);
    buf_free(&a->rewrite_buf);
    a->last_rewrite_ok = 0;
}

static void rewrite_finish(struct aof *a, int status, int64_t now) {
    a->child = 0;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        rewrite_abort(a, "child process failed");
        return;
    }

    if (aof_flush(a, now) < 0) {
        rewrite_abort(a, "could not flush the current AOF");
        return;
    }

    int fd = open(a->tmp_path, O_WRONLY | O_APPEND);
    if (fd < 0) {
        rewrite_abort(a, strerror(errno));
        return;
    }
    if (write_all(fd, a->rewrite_buf.p, a->rewrite_buf.len) < 0 || fsync(fd) < 0) {
        close(fd);
        rewrite_abort(a, strerror(errno));
        return;
    }
    if (rename(a->tmp_path, a->path) < 0) {
        close(fd);
        rewrite_abort(a, strerror(errno));
        return;
    }
    fsync_parent_dir(a->path);

    close(a->fd);
    a->fd = fd;
    struct stat st;
    if (fstat(fd, &st) == 0) a->size = a->base_size = (long long)st.st_size;
    a->need_fsync = 0;
    a->last_fsync = now;
    a->last_rewrite_ok = 1;
    buf_free(&a->rewrite_buf);
    log_msg("AOF rewrite done, new size %lld bytes", a->size);
}

void aof_cron(struct aof *a, const dict *db, int64_t now) {
    aof_flush(a, now);

    if (a->policy == AOF_FSYNC_EVERYSEC && a->need_fsync && now - a->last_fsync >= 1000) {
        if (fsync(a->fd) == 0) {
            a->need_fsync = 0;
        } else {
            a->write_err = errno;
            log_msg("error fsyncing the AOF: %s", strerror(errno));
        }
        a->last_fsync = now;
    }

    if (a->child) {
        int status;
        pid_t r = waitpid(a->child, &status, WNOHANG);
        if (r == a->child) {
            rewrite_finish(a, status, now);
        } else if (r < 0 && errno != EINTR) {
            a->child = 0;
            rewrite_abort(a, strerror(errno));
        }
    } else if (a->size >= AOF_AUTO_REWRITE_MIN && a->size >= a->base_size * 2) {
        aof_rewrite_start(a, db, now);
    }
}

int aof_write_error(const struct aof *a) { return a->write_err; }

void aof_info(const struct aof *a, buf *out) {
    buf_printf(out,
               "aof_enabled:1\r\n"
               "aof_fsync:%s\r\n"
               "aof_rewrite_in_progress:%d\r\n"
               "aof_last_rewrite_status:%s\r\n"
               "aof_last_write_status:%s\r\n"
               "aof_current_size:%lld\r\n"
               "aof_base_size:%lld\r\n"
               "aof_pending_bytes:%zu\r\n",
               policy_name(a->policy), a->child ? 1 : 0, a->last_rewrite_ok ? "ok" : "err",
               a->write_err ? "err" : "ok", a->size, a->base_size, a->pending.len);
}

void aof_close(struct aof *a) {
    if (!a) return;
    if (a->child) {
        kill(a->child, SIGKILL);
        waitpid(a->child, NULL, 0);
        unlink(a->tmp_path);
    }
    aof_flush(a, now_ms());
    fsync(a->fd);
    close(a->fd);
    buf_free(&a->pending);
    buf_free(&a->rewrite_buf);
    free(a->path);
    free(a->tmp_path);
    free(a);
}

int aof_load(const char *path, struct server *s) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        if (errno == ENOENT) return 0;
        log_msg("cannot open AOF %s: %s", path, strerror(errno));
        return -1;
    }

    int64_t started = now_ms();
    buf in = {0}, reply = {0};
    long long base = 0;
    unsigned long long commands = 0;
    int rc = -1;

    s->loading = 1;
    for (;;) {
        if (buf_reserve(&in, LOAD_CHUNK) < 0) {
            log_msg("out of memory loading the AOF");
            goto done;
        }
        ssize_t n = read(fd, in.p + in.len, LOAD_CHUNK);
        if (n < 0) {
            if (errno == EINTR) continue;
            log_msg("error reading the AOF: %s", strerror(errno));
            goto done;
        }
        if (n == 0) break;
        in.len += (size_t)n;

        size_t off = 0;
        for (;;) {
            request req;
            const char *err = NULL;
            long used = proto_parse(in.p + off, in.len - off, &req, &err);
            if (used == 0) break;
            if (used < 0) {
                log_msg("AOF is corrupted at offset %lld: %s", base + (long long)off, err);
                goto done;
            }
            if (req.argc > 0) {
                s->now = now_ms();
                reply.len = 0;
                cmd_exec(s, &req, &reply);
                if (reply.len > 0 && reply.p[0] == '-') {
                    log_msg("AOF command at offset %lld failed: %.*s", base + (long long)off,
                            (int)(reply.len > 2 ? reply.len - 2 : reply.len), reply.p);
                    goto done;
                }
                commands++;
            }
            off += (size_t)used;
        }
        buf_consume(&in, off);
        base += (long long)off;
    }

    if (in.len > 0) {
        log_msg("AOF ends with an incomplete command (%zu bytes at offset %lld), "
                "probably from a crash; truncating it",
                in.len, base);
        if (truncate(path, (off_t)base) < 0) {
            log_msg("cannot truncate the AOF: %s", strerror(errno));
            goto done;
        }
    }
    log_msg("loaded %llu commands from %s in %lld ms", commands, path,
            (long long)(now_ms() - started));
    rc = 0;

done:
    s->loading = 0;
    close(fd);
    buf_free(&in);
    buf_free(&reply);
    return rc;
}
