/* Socket setup. The same code as tcp-server-c (chapter 1 of that guide). */
#include "socket_ops.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

int make_socket_non_blocking(int sock_fd)
{
    int flags = 0;
    int status = 0;

    flags = fcntl(sock_fd, F_GETFL, 0);
    if (flags == -1) {
        perror("fcntl");
        return -1;
    }

    flags |= O_NONBLOCK;
    status = fcntl(sock_fd, F_SETFL, flags);
    if (status == -1) {
        perror("fcntl set");
        return -1;
    }

    return 0;
}

int create_and_bind(const char *port)
{
    struct addrinfo hints;
    struct addrinfo *result = NULL;
    struct addrinfo *addr_iter = NULL;
    int status = 0;
    int sfd = -1;

    memset(&hints, 0, sizeof(struct addrinfo));
    hints.ai_family = AF_UNSPEC;     /* Return IPv4 and IPv6 choices */
    hints.ai_socktype = SOCK_STREAM; /* We want a TCP socket */
    hints.ai_flags = AI_PASSIVE;     /* All interfaces */

    status = getaddrinfo(NULL, port, &hints, &result);
    if (status != 0) {
        if (fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(status)) < 0) {
            perror("fprintf error");
        }
        return -1;
    }

    for (addr_iter = result; addr_iter != NULL; addr_iter = addr_iter->ai_next) {
        sfd = socket(addr_iter->ai_family, addr_iter->ai_socktype, addr_iter->ai_protocol);
        if (sfd == -1) {
            continue;
        }

        /* Set SO_REUSEADDR to allow restarting server immediately */
        int enable = 1;
        if (setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(int)) < 0) {
            perror("setsockopt(SO_REUSEADDR) failed");
            if (close(sfd) != 0) {
                perror("close failed setsockopt");
            }
            continue;
        }

        status = bind(sfd, addr_iter->ai_addr, addr_iter->ai_addrlen);
        if (status == 0) {
            /* We managed to bind successfully! */
            break;
        }

        if (close(sfd) != 0) {
            perror("close failed bind");
        }
        sfd = -1;
    }

    freeaddrinfo(result);

    if (addr_iter == NULL) {
        if (fprintf(stderr, "Could not bind\n") < 0) {
            perror("fprintf failed bind");
        }
        return -1;
    }

    return sfd;
}

int make_listen_socket(const char *port, int backlog)
{
    int sfd = -1;

    sfd = create_and_bind(port);
    if (sfd == -1) {
        return -1; // Specific error printed in create_and_bind
    }

    if (make_socket_non_blocking(sfd) == -1) {
        if (close(sfd) != 0) {
            perror("close failed non-blocking listen");
        }
        return -1;
    }

    if (listen(sfd, backlog) == -1) {
        perror("listen");
        if (close(sfd) != 0) {
            perror("close failed listen");
        }
        return -1;
    }

    return sfd;
}
