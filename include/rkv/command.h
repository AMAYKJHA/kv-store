#ifndef RKV_COMMAND_H
#define RKV_COMMAND_H

#include "rkv/resp.h"
#include "rkv/store.h"
#include "rkv/util_buf.h"

/* Run one parsed command against the store, appending its RESP reply to out.
   Returns 1 if the connection should close once the reply is flushed (QUIT),
   0 otherwise. Unknown commands and arity errors are reported as reply
   errors, not by returning nonzero. */
int rkv_command_exec(store *s, const resp_request *req, rkv_buf *out);

#endif
