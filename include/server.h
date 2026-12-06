#ifndef SERVER_H
#define SERVER_H

#include "commands.h"

typedef struct {
    const char *port;
    int backlog;
    store_t *store; /* already loaded from the log */
} server_config_t;

/* Serves clients until SIGINT or SIGTERM. Returns 0, or -1 if it could not
 * start. */
int server_run(const server_config_t *config);

/* Signal handler: asks server_run to stop. Async-signal-safe. */
void server_stop_signal_handler(int sig);

#endif /* SERVER_H */
