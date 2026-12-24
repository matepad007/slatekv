# slatekv

Redis-compatible key-value server in C. Works with redis-cli and regular Redis clients.

## Build

```sh
make
./slatekv -p 7379
./slatekv -a data.aof
./slatekv -a data.aof -f always
```

| Flag | Default | |
| --- | --- | --- |
| `-b` | `127.0.0.1` | listen address |
| `-p` | `7379` | port |
| `-a` | off | append-only file |
| `-f` | `everysec` | fsync policy: `always`, `everysec`, `no` |

## Commands

- Strings: GET, SET, MGET, MSET, GETDEL, INCR, DECR, INCRBY, DECRBY, APPEND, STRLEN
- Keys: DEL, UNLINK, EXISTS, TYPE, KEYS, RENAME
- Expiry: EXPIRE, PEXPIRE, EXPIREAT, PEXPIREAT, TTL, PTTL, PERSIST
- Server: PING, ECHO, INFO, DBSIZE, FLUSHALL, FLUSHDB, BGREWRITEAOF, QUIT

SET supports NX, XX, GET, EX, PX, EXAT, PXAT and KEEPTTL.

## Persistence

Writes are appended to the AOF and replayed on startup. Expire times are stored as absolute timestamps. If the server crashes mid-write, the partial command at the end of the file is dropped on the next start. BGREWRITEAOF compacts the file in the background, and it also runs on its own once the file passes 64 MB and has doubled in size.

## Tests

```sh
make test
python3 tests/test_server.py ./slatekv
```

## Benchmark

```sh
./bench/slatebench -t set -n 200000
./bench/slatebench -t get -n 1000000 -P 16
```

## Notes

- There's no auth, so don't expose it to the internet.
- Only strings for now. Lists and hashes are next.

MIT license.
