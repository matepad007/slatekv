#ifndef SLATE_CMD_H
#define SLATE_CMD_H

#include "buf.h"
#include "dict.h"
#include "proto.h"

enum cmd_result {
    CMD_OK,
    CMD_CLOSE,
};

enum cmd_result cmd_exec(dict *db, const request *req, buf *out);

#endif
