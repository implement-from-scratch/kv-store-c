#include "server.h"

#include "buffer.h"
#include "resp.h"
#include "socket_ops.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_EVENTS 128
#define MAX_FDS 4096
/* Stop parsing a client's commands while this much of its output waits. */
#define OUTPUT_HIGH_WATER (1024 * 1024)
/* Largest input a client may buffer without completing a command. */
#define INPUT_LIMIT (RESP_MAX_BULK + 64 * 1024)

typedef struct {
    int fd;
    buffer_t in;    /* bytes read, not yet run as commands */
    buffer_t out;   /* replies not yet sent */
    size_t out_pos; /* how much of out has been sent */
    bool quit;      /* close once the output is sent (QUIT or protocol error) */
    bool peer_closed;
} client_t;

static volatile sig_atomic_t g_running = 1;
static client_t *g_clients[MAX_FDS];
static int g_epoll_fd = -1;

void server_stop_signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

static void client_close(client_t *c)
{
    epoll_ctl(g_epoll_fd, EPOLL_CTL_DEL, c->fd, NULL);
    close(c->fd);
    g_clients[c->fd] = NULL;
    buffer_free(&c->in);
    buffer_free(&c->out);
    free(c);
}

/* Reads until EAGAIN or EOF. Returns -1 on a socket error or memory failure. */
static int client_read(client_t *c)
{
    for (;;) {
        if (!buffer_reserve(&c->in, 16384)) {
            return -1;
        }
        ssize_t n = read(c->fd, c->in.data + c->in.len, c->in.cap - c->in.len);
        if (n > 0) {
            c->in.len += (size_t)n;
            if (c->in.len > INPUT_LIMIT) {
                return 0; /* stop reading; parsing will reject the command */
            }
        } else if (n == 0) {
            c->peer_closed = true;
            return 0;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        } else {
            return -1;
        }
    }
}

/* Writes pending output. Returns 1 when all is sent, 0 if the socket is
 * full, -1 on error. */
static int client_flush(client_t *c)
{
    while (c->out_pos < c->out.len) {
        ssize_t n = write(c->fd, c->out.data + c->out_pos, c->out.len - c->out_pos);
        if (n > 0) {
            c->out_pos += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return 0;
        } else {
            return -1;
        }
    }
    c->out.len = 0;
    c->out_pos = 0;
    return 1;
}

/* Runs every complete command in the input buffer, in order, until the
 * output reaches the high-water mark. Returns true if it ran any command. */
static bool client_process(store_t *store, client_t *c, resp_command_t *cmd)
{
    size_t used = 0;
    bool progressed = false;
    while (!c->quit && c->out.len - c->out_pos < OUTPUT_HIGH_WATER) {
        resp_status_t status = resp_parse_command(c->in.data + used, c->in.len - used, cmd);
        if (status == RESP_INCOMPLETE) {
            if (c->in.len - used > INPUT_LIMIT) {
                resp_error(&c->out, "ERR Protocol error: request too large");
                c->quit = true;
            }
            break;
        }
        if (status == RESP_ERROR) {
            /* After a protocol error the stream cannot be resynchronised. */
            char message[160];
            snprintf(message, sizeof(message), "ERR %s", cmd->error);
            resp_error(&c->out, message);
            c->quit = true;
            break;
        }
        used += cmd->consumed;
        progressed = true;
        if (cmd->argc > 0 && !command_execute(store, cmd, &c->out)) {
            c->quit = true;
        }
    }
    buffer_consume(&c->in, used);
    return progressed;
}

static void client_handle(store_t *store, client_t *c, resp_command_t *cmd)
{
    for (;;) {
        if (!c->peer_closed && !c->quit && client_read(c) < 0) {
            client_close(c);
            return;
        }
        bool progressed = client_process(store, c, cmd);
        int flushed = client_flush(c);
        if (flushed < 0) {
            client_close(c);
            return;
        }
        if (flushed == 0) {
            break; /* the socket is full: wait for EPOLLOUT */
        }
        if (c->quit) {
            client_close(c);
            return;
        }
        /* All output is sent. Commands held back by the high-water mark may
         * still be waiting; go round again while that makes progress. */
        if (progressed && c->in.len > 0) {
            continue;
        }
        /* A client that has closed can send nothing more; whatever is left
         * is an incomplete command that will never finish. */
        if (c->peer_closed) {
            client_close(c);
            return;
        }
        break;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET | (c->out.len > c->out_pos ? EPOLLOUT : 0);
    ev.data.fd = c->fd;
    if (epoll_ctl(g_epoll_fd, EPOLL_CTL_MOD, c->fd, &ev) < 0) {
        client_close(c);
    }
}

static void accept_all(store_t *store, int listen_fd, resp_command_t *cmd)
{
    for (;;) {
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                perror("accept");
            }
            return;
        }
        if (fd >= MAX_FDS || make_socket_non_blocking(fd) < 0) {
            close(fd);
            continue;
        }
        client_t *c = calloc(1, sizeof(*c));
        if (c == NULL) {
            close(fd);
            continue;
        }
        c->fd = fd;
        buffer_init(&c->in);
        buffer_init(&c->out);
        g_clients[fd] = c;
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN | EPOLLET;
        ev.data.fd = fd;
        if (epoll_ctl(g_epoll_fd, EPOLL_CTL_ADD, fd, &ev) < 0) {
            client_close(c);
            continue;
        }
        client_handle(store, c, cmd); /* data may have arrived already */
    }
}

int server_run(const server_config_t *config)
{
    int listen_fd = make_listen_socket(config->port, config->backlog);
    if (listen_fd < 0) {
        return -1;
    }
    g_epoll_fd = epoll_create1(0);
    if (g_epoll_fd < 0) {
        perror("epoll_create1");
        close(listen_fd);
        return -1;
    }
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = listen_fd;
    if (epoll_ctl(g_epoll_fd, EPOLL_CTL_ADD, listen_fd, &ev) < 0) {
        perror("epoll_ctl");
        close(listen_fd);
        close(g_epoll_fd);
        return -1;
    }

    /* One parse result is reused for every command (it holds 1024 argument
     * slots, too large for each call's stack frame). */
    resp_command_t *cmd = malloc(sizeof(*cmd));
    if (cmd == NULL) {
        close(listen_fd);
        close(g_epoll_fd);
        return -1;
    }

    printf("Ready to accept connections on port %s\n", config->port);
    fflush(stdout);

    struct epoll_event events[MAX_EVENTS];
    int status = 0;
    while (g_running) {
        /* Wake at least once a second, so FSYNC_EVERYSEC can run. */
        int n = epoll_wait(g_epoll_fd, events, MAX_EVENTS, 1000);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("epoll_wait");
            status = -1;
            break;
        }
        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;
            if (fd == listen_fd) {
                accept_all(config->store, listen_fd, cmd);
            } else if (fd >= 0 && fd < MAX_FDS && g_clients[fd]) {
                if (events[i].events & EPOLLERR) {
                    client_close(g_clients[fd]);
                } else {
                    client_handle(config->store, g_clients[fd], cmd);
                }
            }
        }
        if (config->store->aof) {
            aof_tick(config->store->aof, time(NULL));
        }
    }

    printf("Shutting down\n");
    for (int fd = 0; fd < MAX_FDS; fd++) {
        if (g_clients[fd]) {
            client_close(g_clients[fd]);
        }
    }
    free(cmd);
    close(listen_fd);
    close(g_epoll_fd);
    return status;
}
