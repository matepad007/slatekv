#ifndef SLATE_CMD_H
#define SLATE_CMD_H

#include "buf.h"
#include "proto.h"
#include "server.h"

enum cmd_result {
    CMD_OK,
    CMD_CLOSE,
};

enum cmd_result cmd_exec(struct server *s, const request *req, buf *out);

void cmd_active_expire(struct server *s);

#endif
