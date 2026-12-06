#ifndef SOCKET_OPS_H
#define SOCKET_OPS_H

#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>

/**
 * Creates a socket, binds it to the specified port, and prepares it for listening.
 * Returns the file descriptor on success, or -1 on error.
 */
int create_and_bind(const char *port);

/**
 * Makes a file descriptor non-blocking.
 * Returns 0 on success, -1 on error.
 */
int make_socket_non_blocking(int sfd);

/**
 * Creates a listening socket on the specified port with the given backlog.
 * Returns the file descriptor on success, or -1 on error.
 */
int make_listen_socket(const char *port, int backlog);

#endif // SOCKET_OPS_H
