/* kv-store-c: an in-memory key-value server that speaks RESP and keeps an
 * append-only log on disk. */
#include "aof.h"
#include "commands.h"
#include "server.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-p port] [-f file] [-s always|everysec|no] [-n]\n"
            "  -p  port to listen on (default 6379)\n"
            "  -f  append-only file (default appendonly.aof)\n"
            "  -s  when to fsync the file (default everysec)\n"
            "  -n  no persistence: keep data in memory only\n",
            prog);
}

static int install_signals(void)
{
    struct sigaction stop;
    memset(&stop, 0, sizeof(stop));
    stop.sa_handler = server_stop_signal_handler;
    sigemptyset(&stop.sa_mask);
    if (sigaction(SIGINT, &stop, NULL) < 0 || sigaction(SIGTERM, &stop, NULL) < 0) {
        return -1;
    }
    struct sigaction ignore;
    memset(&ignore, 0, sizeof(ignore));
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    return sigaction(SIGPIPE, &ignore, NULL);
}

int main(int argc, char *argv[])
{
    const char *port = "6379";
    const char *path = "appendonly.aof";
    fsync_policy_t policy = FSYNC_EVERYSEC;
    bool persist = true;
    int opt;

    while ((opt = getopt(argc, argv, "p:f:s:nh")) != -1) {
        switch (opt) {
            case 'p':
                port = optarg;
                break;
            case 'f':
                path = optarg;
                break;
            case 's':
                if (strcmp(optarg, "always") == 0) {
                    policy = FSYNC_ALWAYS;
                } else if (strcmp(optarg, "everysec") == 0) {
                    policy = FSYNC_EVERYSEC;
                } else if (strcmp(optarg, "no") == 0) {
                    policy = FSYNC_NO;
                } else {
                    usage(argv[0]);
                    return EXIT_FAILURE;
                }
                break;
            case 'n':
                persist = false;
                break;
            default:
                usage(argv[0]);
                return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    if (optind != argc) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    store_t store;
    store.aof = NULL;
    if (!table_init(&store.table)) {
        fprintf(stderr, "out of memory\n");
        return EXIT_FAILURE;
    }

    aof_t aof;
    if (persist) {
        /* Rebuild the data from the log before accepting any client. */
        aof_replay_stats_t stats;
        if (aof_replay(path, command_replay, &store, &stats) != 0) {
            fprintf(stderr, "cannot load %s: the file is unreadable or corrupt\n", path);
            table_free(&store.table);
            return EXIT_FAILURE;
        }
        if (stats.truncated_bytes > 0) {
            printf("Removed an incomplete command (%zu bytes) from the end of %s\n",
                   stats.truncated_bytes,
                   path);
        }
        printf("Loaded %zu commands from %s (%zu keys)\n", stats.commands, path, store.table.count);
        if (aof_open(&aof, path, policy) != 0) {
            perror(path);
            table_free(&store.table);
            return EXIT_FAILURE;
        }
        store.aof = &aof;
    }

    if (install_signals() < 0) {
        perror("sigaction");
        return EXIT_FAILURE;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);

    server_config_t config = {.port = port, .backlog = 128, .store = &store};
    int status = server_run(&config);

    if (store.aof) {
        aof_close(store.aof);
    }
    table_free(&store.table);
    return status == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
