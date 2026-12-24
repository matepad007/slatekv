# slatekv

Small Redis-compatible key-value server in C. Work in progress.

```sh
make
./slatekv -p 7379
```

Supports PING, ECHO, GET, SET, DEL, EXISTS, DBSIZE, FLUSHALL and QUIT.

```sh
make test
python3 tests/test_server.py ./slatekv
```

MIT license.
