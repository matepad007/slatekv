
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct conn {
    int fd;
    char *out;
    size_t out_len, out_pos;
    char *in;
    size_t in_len, in_cap;
    long pending;
    int64_t batch_start;
};

static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void die(const char *msg) {
    perror(msg);
    exit(1);
}

static int connect_to(const char *host, const char *port) {
    struct addrinfo hints, *res, *ai;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(host, port, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "%s:%s: %s\n", host, port, gai_strerror(rc));
        exit(1);
    }
    int fd = -1;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) die("connect");
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

static size_t reply_len(const char *p, size_t n) {
    const char *nl = n > 1 ? memchr(p, '\n', n) : NULL;
    if (!nl) return 0;
    size_t line = (size_t)(nl - p) + 1;
    if (p[0] != '$') return line;
    long blen = strtol(p + 1, NULL, 10);
    if (blen < 0) return line;
    size_t total = line + (size_t)blen + 2;
    return total <= n ? total : 0;
}

static size_t append_cmd(char *dst, const char *cmd, const char *key, size_t klen,
                         const char *val, size_t vlen) {
    size_t n = 0;
    size_t clen = strlen(cmd);
    n += (size_t)sprintf(dst + n, "*%d\r\n$%zu\r\n%s\r\n$%zu\r\n", val ? 3 : 2, clen, cmd, klen);
    memcpy(dst + n, key, klen);
    n += klen;
    memcpy(dst + n, "\r\n", 2);
    n += 2;
    if (val) {
        n += (size_t)sprintf(dst + n, "$%zu\r\n", vlen);
        memcpy(dst + n, val, vlen);
        n += vlen;
        memcpy(dst + n, "\r\n", 2);
        n += 2;
    }
    return n;
}

static int cmp_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

__attribute__((noreturn)) static void usage(void) {
    fprintf(stderr,
            "usage: slatebench [-h host] [-p port] [-c clients] [-n requests]\n"
            "                  [-P pipeline] [-d value-size] [-r keyspace] [-t set|get|incr]\n");
    exit(2);
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1", *port = "7379", *test = "set";
    long clients = 50, requests = 100000, pipeline = 1, dsize = 16, keyspace = 100000;
    int opt;
    while ((opt = getopt(argc, argv, "h:p:c:n:P:d:r:t:")) != -1) {
        switch (opt) {
        case 'h': host = optarg; break;
        case 'p': port = optarg; break;
        case 'c': clients = atol(optarg); break;
        case 'n': requests = atol(optarg); break;
        case 'P': pipeline = atol(optarg); break;
        case 'd': dsize = atol(optarg); break;
        case 'r': keyspace = atol(optarg); break;
        case 't': test = optarg; break;
        default: usage();
        }
    }
    if (clients < 1 || requests < 1 || pipeline < 1 || dsize < 0 || keyspace < 1) usage();
    const char *cmd;
    int with_value = 0;
    if (strcmp(test, "set") == 0) {
        cmd = "SET";
        with_value = 1;
    } else if (strcmp(test, "get") == 0) {
        cmd = "GET";
    } else if (strcmp(test, "incr") == 0) {
        cmd = "INCR";
    } else {
        usage();
    }

    const char *key_prefix = strcmp(cmd, "INCR") == 0 ? "counter" : "key";
    char *value = malloc((size_t)dsize + 1);
    memset(value, 'x', (size_t)dsize);

    struct conn *conns = calloc((size_t)clients, sizeof(*conns));
    struct pollfd *pfds = calloc((size_t)clients, sizeof(*pfds));
    size_t max_req = 64 + 32 + (size_t)dsize + 32;
    long max_batches = requests / pipeline + clients + 1;
    int64_t *lat = malloc((size_t)max_batches * sizeof(*lat));
    if (!value || !conns || !pfds || !lat) die("malloc");
    for (long i = 0; i < clients; i++) {
        conns[i].fd = connect_to(host, port);
        conns[i].out = malloc(max_req * (size_t)pipeline);
        conns[i].in_cap = 1 << 16;
        conns[i].in = malloc(conns[i].in_cap);
        if (!conns[i].out || !conns[i].in) die("malloc");
    }

    long sent = 0, done = 0, nlat = 0;
    unsigned seed = 12345;
    int64_t start = now_us();

    while (done < requests) {
        for (long i = 0; i < clients; i++) {
            struct conn *c = &conns[i];
            if (c->pending == 0 && sent < requests) {
                long batch = pipeline < requests - sent ? pipeline : requests - sent;
                c->out_len = c->out_pos = 0;
                for (long b = 0; b < batch; b++) {
                    char key[32];
                    seed = seed * 1103515245u + 12345u;
                    int klen = snprintf(key, sizeof(key), "%s:%010lu", key_prefix,
                                        (unsigned long)((seed >> 8) % (unsigned long)keyspace));
                    c->out_len += append_cmd(c->out + c->out_len, cmd, key, (size_t)klen,
                                             with_value ? value : NULL, (size_t)dsize);
                }
                c->pending = batch;
                c->batch_start = now_us();
                sent += batch;
            }
            pfds[i].fd = c->fd;
            pfds[i].events = POLLIN | (c->out_pos < c->out_len ? POLLOUT : 0);
        }

        if (poll(pfds, (nfds_t)clients, 1000) < 0 && errno != EINTR) die("poll");

        for (long i = 0; i < clients; i++) {
            struct conn *c = &conns[i];
            if (pfds[i].revents & POLLOUT) {
                ssize_t w = write(c->fd, c->out + c->out_pos, c->out_len - c->out_pos);
                if (w < 0 && errno != EAGAIN) die("write");
                if (w > 0) c->out_pos += (size_t)w;
            }
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                if (c->in_cap - c->in_len < 4096) {
                    c->in_cap *= 2;
                    c->in = realloc(c->in, c->in_cap);
                    if (!c->in) die("realloc");
                }
                ssize_t r = read(c->fd, c->in + c->in_len, c->in_cap - c->in_len);
                if (r == 0) {
                    fprintf(stderr, "server closed the connection\n");
                    return 1;
                }
                if (r < 0 && errno != EAGAIN) die("read");
                if (r > 0) c->in_len += (size_t)r;

                size_t off = 0, n;
                while (c->pending > 0 && (n = reply_len(c->in + off, c->in_len - off)) > 0) {
                    if (c->in[off] == '-') {
                        fprintf(stderr, "server error: %.*s", (int)n, c->in + off);
                        return 1;
                    }
                    off += n;
                    c->pending--;
                    done++;
                }
                memmove(c->in, c->in + off, c->in_len - off);
                c->in_len -= off;
                if (c->pending == 0 && c->out_len > 0) {
                    lat[nlat++] = now_us() - c->batch_start;
                    c->out_len = 0;
                }
            }
        }
    }

    double secs = (double)(now_us() - start) / 1e6;
    qsort(lat, (size_t)nlat, sizeof(*lat), cmp_i64);
    printf("%s: %ld requests, %ld clients, pipeline %ld, %ld byte values\n", test, requests,
           clients, pipeline, dsize);
    printf("  throughput  %.0f requests/sec\n", (double)requests / secs);
    printf("  latency     p50 %.3f ms   p99 %.3f ms   max %.3f ms\n",
           (double)lat[nlat / 2] / 1000.0, (double)lat[(nlat * 99) / 100] / 1000.0,
           (double)lat[nlat - 1] / 1000.0);

    for (long i = 0; i < clients; i++) {
        close(conns[i].fd);
        free(conns[i].out);
        free(conns[i].in);
    }
    free(conns);
    free(pfds);
    free(lat);
    free(value);
    return 0;
}
