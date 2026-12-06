#ifndef COMMANDS_H
#define COMMANDS_H

#include "aof.h"
#include "buffer.h"
#include "hashtable.h"
#include "resp.h"

#include <stdbool.h>

typedef struct {
    table_t table;
    aof_t *aof; /* NULL while replaying the log, or when persistence is off */
} store_t;

/*
 * Runs one command: changes the store, appends the change to the log, and
 * writes the reply to out. The log is written before the reply, so a client
 * never hears "OK" for a write that is not in the log.
 *
 * Returns false when the connection should be closed after the reply (QUIT).
 */
bool command_execute(store_t *store, const resp_command_t *cmd, buffer_t *out);

/* Applies a command read from the log: same effect, no reply, no logging. */
bool command_replay(const resp_command_t *cmd, void *store);

#endif /* COMMANDS_H */
