#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "aof.h"
#include "buf.h"
#include "cmd.h"
#include "dict.h"
#include "proto.h"
#include "server.h"
#include "util.h"

#define READ_CHUNK 16384
#define MAX_QUERY_BYTES (128u * 1024 * 1024)
#define OUTPUT_HIGH_WATER (8u * 1024 * 1024)
#define TICK_MS 100

struct client {
    int fd;
    buf in;
    buf out;
    int closing;
    int dead;
};

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig) {
    (void)sig;
    stop_requested = 1;
}

static int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int listen_on(const char *host, const char *port) {
    struct addrinfo hints, *res, *ai;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    int rc = getaddrinfo(host, port, &hints, &res);
    if (rc != 0) {
        log_msg("cannot resolve %s:%s: %s", host, port, gai_strerror(rc));
        return -1;
    }

    int fd = -1;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && listen(fd, 128) == 0 &&
            set_nonblocking(fd) == 0)
            break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) log_msg("cannot listen on %s:%s: %s", host, port, strerror(errno));
    return fd;
}

static void client_free(struct client *c) {
    close(c->fd);
    buf_free(&c->in);
    buf_free(&c->out);
    free(c);
}

static void process_input(struct client *c, struct server *s) {
    size_t off = 0;
    while (!c->closing && off < c->in.len && c->out.len < OUTPUT_HIGH_WATER) {
        request req;
        const char *err = NULL;
        long n = proto_parse(c->in.p + off, c->in.len - off, &req, &err);
        if (n == 0) break;
        if (n < 0) {
            buf_printf(&c->out, "-ERR Protocol error: %s\r\n", err);
            c->closing = 1;
            break;
        }
        off += (size_t)n;
        s->now = now_ms();
        if (cmd_exec(s, &req, &c->out) == CMD_CLOSE) c->closing = 1;
    }
    buf_consume(&c->in, off);

    if (!c->closing && c->in.len > MAX_QUERY_BYTES) {
        buf_printf(&c->out, "-ERR Protocol error: request too large\r\n");
        c->closing = 1;
    }
}

static void handle_read(struct client *c, struct server *s) {
    if (buf_reserve(&c->in, READ_CHUNK) < 0) {
        c->dead = 1;
        return;
    }
    ssize_t n = read(c->fd, c->in.p + c->in.len, READ_CHUNK);
    if (n == 0) {
        c->dead = 1;
        return;
    }
    if (n < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) c->dead = 1;
        return;
    }
    c->in.len += (size_t)n;
    process_input(c, s);
}

static void handle_write(struct client *c) {
    while (c->out.len > 0) {
        ssize_t n = write(c->fd, c->out.p, c->out.len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) c->dead = 1;
            return;
        }
        buf_consume(&c->out, (size_t)n);
    }
    if (c->closing) c->dead = 1;
}

static void accept_clients(int lfd, struct client ***clients, size_t *nclients, size_t *cap) {
    for (;;) {
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                log_msg("accept: %s", strerror(errno));
            return;
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (set_nonblocking(fd) < 0) {
            close(fd);
            continue;
        }
        if (*nclients == *cap) {
            size_t ncap = *cap ? *cap * 2 : 16;
            struct client **nc = realloc(*clients, ncap * sizeof(*nc));
            if (!nc) {
                close(fd);
                continue;
            }
            *clients = nc;
            *cap = ncap;
        }
        struct client *c = calloc(1, sizeof(*c));
        if (!c) {
            close(fd);
            continue;
        }
        c->fd = fd;
        (*clients)[(*nclients)++] = c;
    }
}

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [-b address] [-p port] [-a file [-f policy]]\n"
            "  -b address   address to listen on (default 127.0.0.1)\n"
            "  -p port      port to listen on (default 7379)\n"
            "  -a file      enable persistence with this append-only file\n"
            "  -f policy    when to fsync the file: always, everysec (default) or no\n"
            "  -v           print the version and exit\n",
            prog);
}

static void run_timers(struct server *s) {
    cmd_active_expire(s);
    if (s->aof) aof_cron(s->aof, s->db, s->now);
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    const char *port = "7379";
    const char *aof_path = NULL;
    enum aof_fsync policy = AOF_FSYNC_EVERYSEC;
    int opt, ok;
    while ((opt = getopt(argc, argv, "b:p:a:f:vh")) != -1) {
        switch (opt) {
        case 'b': host = optarg; break;
        case 'p': port = optarg; break;
        case 'a': aof_path = optarg; break;
        case 'f':
            policy = aof_parse_policy(optarg, &ok);
            if (!ok) {
                fprintf(stderr, "unknown fsync policy '%s'\n", optarg);
                return 2;
            }
            break;
        case 'v': printf("slatekv %s\n", SLATEKV_VERSION); return 0;
        default: usage(argv[0]); return opt == 'h' ? 0 : 2;
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    struct server s;
    memset(&s, 0, sizeof(s));
    s.port = port;
    s.start_ms = s.now = now_ms();
    s.db = dict_new();
    if (!s.db) {
        log_msg("out of memory");
        return 1;
    }

    if (aof_path) {
        if (aof_load(aof_path, &s) < 0) return 1;
        s.aof = aof_open(aof_path, policy);
        if (!s.aof) return 1;
    }

    int lfd = listen_on(host, port);
    if (lfd < 0) return 1;
    log_msg("slatekv %s listening on %s:%s%s", SLATEKV_VERSION, host, port,
            aof_path ? ", persistence on" : "");

    struct client **clients = NULL;
    size_t nclients = 0, cap = 0;
    struct pollfd *pfds = NULL;
    size_t pfd_cap = 0;
    int64_t last_timers = 0;

    while (!stop_requested) {
        if (nclients + 1 > pfd_cap) {
            size_t ncap = (nclients + 1) * 2;
            struct pollfd *np = realloc(pfds, ncap * sizeof(*np));
            if (!np) {
                log_msg("out of memory");
                break;
            }
            pfds = np;
            pfd_cap = ncap;
        }

        pfds[0].fd = lfd;
        pfds[0].events = POLLIN;
        for (size_t i = 0; i < nclients; i++) {
            struct client *c = clients[i];
            pfds[i + 1].fd = c->fd;
            pfds[i + 1].events = 0;
            if (!c->closing && c->out.len < OUTPUT_HIGH_WATER) pfds[i + 1].events |= POLLIN;
            if (c->out.len > 0) pfds[i + 1].events |= POLLOUT;
        }

        size_t polled = nclients;
        if (poll(pfds, polled + 1, TICK_MS) < 0) {
            if (errno == EINTR) continue;
            log_msg("poll: %s", strerror(errno));
            break;
        }
        s.now = now_ms();

        for (size_t i = 0; i < polled; i++) {
            struct client *c = clients[i];
            short re = pfds[i + 1].revents;
            if (re & POLLIN) handle_read(c, &s);
            else if (re & (POLLERR | POLLHUP | POLLNVAL)) c->dead = 1;
            if (!c->dead && !c->closing && c->in.len > 0 && c->out.len == 0)
                process_input(c, &s);
        }

        if (s.aof && aof_flush(s.aof, s.now) < 0 && policy == AOF_FSYNC_ALWAYS) {
            log_msg("cannot keep the 'always' fsync promise after a failed AOF write, exiting");
            break;
        }

        for (size_t i = 0; i < polled; i++) {
            struct client *c = clients[i];
            if (!c->dead && c->out.len > 0) handle_write(c);
            else if (!c->dead && c->closing) c->dead = 1;
        }

        if (s.now - last_timers >= TICK_MS) {
            run_timers(&s);
            last_timers = s.now;
        }

        if (pfds[0].revents & POLLIN) {
            size_t before = nclients;
            accept_clients(lfd, &clients, &nclients, &cap);
            s.total_connections += nclients - before;
        }

        size_t j = 0;
        for (size_t i = 0; i < nclients; i++) {
            if (clients[i]->dead) client_free(clients[i]);
            else clients[j++] = clients[i];
        }
        nclients = j;
        s.clients = nclients;
    }

    log_msg("shutting down");
    for (size_t i = 0; i < nclients; i++) client_free(clients[i]);
    free(clients);
    free(pfds);
    close(lfd);
    aof_close(s.aof);
    dict_free(s.db);
    return 0;
}
