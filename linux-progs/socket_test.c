/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* AF_UNIX stream socket regression for LSSFWO.
 *
 * Exercises the transport the X11 server will use: socketpair, a pathname
 * listener with fork/connect/accept, poll readiness, shutdown EOF and
 * non-blocking EAGAIN.  Prints machine-checkable SOCKET-TEST-* lines. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static int fail(const char *what) {
    printf("SOCKET-TEST-FAIL %s errno=%d\n", what, errno);
    return 1;
}

static int write_all(int fd, const void *buffer, size_t length) {
    const char *bytes = (const char *)buffer;
    while (length != 0) {
        ssize_t written = write(fd, bytes, length);
        if (written <= 0) return -1;
        bytes += written;
        length -= (size_t)written;
    }
    return 0;
}

static int read_all(int fd, void *buffer, size_t length) {
    char *bytes = (char *)buffer;
    while (length != 0) {
        ssize_t got = read(fd, bytes, length);
        if (got <= 0) return -1;
        bytes += got;
        length -= (size_t)got;
    }
    return 0;
}

int main(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return fail("socketpair");
    }

    const char ping[] = "socketpair";
    if (write_all(sv[0], ping, sizeof(ping)) != 0) return fail("pair-write");

    struct pollfd ready;
    ready.fd = sv[1];
    ready.events = POLLIN;
    ready.revents = 0;
    if (poll(&ready, 1, 2000) != 1 || (ready.revents & POLLIN) == 0) {
        return fail("poll-readable");
    }

    char buffer[32];
    if (read_all(sv[1], buffer, sizeof(ping)) != 0) return fail("pair-read");
    if (memcmp(buffer, ping, sizeof(ping)) != 0) return fail("pair-data");

    int flags = fcntl(sv[1], F_GETFL, 0);
    if (flags < 0 || fcntl(sv[1], F_SETFL, flags | O_NONBLOCK) != 0) {
        return fail("set-nonblock");
    }
    errno = 0;
    if (read(sv[1], buffer, sizeof(buffer)) != -1 || errno != EAGAIN) {
        return fail("nonblock-eagain");
    }
    fcntl(sv[1], F_SETFL, flags);

    /* Half-close must surface as EOF on the peer. */
    if (shutdown(sv[0], SHUT_WR) != 0) return fail("shutdown-wr");
    if (read(sv[1], buffer, sizeof(buffer)) != 0) return fail("shutdown-eof");
    close(sv[0]);
    close(sv[1]);

    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) return fail("socket-listener");

    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, "/wnka-x11-test");
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0) {
        return fail("bind");
    }
    if (listen(listener, 4) != 0) return fail("listen");

    struct sockaddr_un local;
    socklen_t local_length = sizeof(local);
    if (getsockname(listener, (struct sockaddr *)&local, &local_length) != 0) {
        return fail("getsockname");
    }
    if (local.sun_family != AF_UNIX || strcmp(local.sun_path,
                                              "/wnka-x11-test") != 0) {
        return fail("getsockname-data");
    }

    pid_t child = fork();
    if (child < 0) return fail("fork");
    if (child == 0) {
        close(listener);
        int client = socket(AF_UNIX, SOCK_STREAM, 0);
        if (client < 0) _exit(10);
        struct sockaddr_un peer;
        memset(&peer, 0, sizeof(peer));
        peer.sun_family = AF_UNIX;
        strcpy(peer.sun_path, "/wnka-x11-test");
        if (connect(client, (struct sockaddr *)&peer, sizeof(peer)) != 0) {
            _exit(11);
        }
        if (write_all(client, "ping", 4) != 0) _exit(12);
        char reply[8];
        if (read_all(client, reply, 4) != 0) _exit(13);
        if (memcmp(reply, "pong", 4) != 0) _exit(14);

        struct sockaddr_un name;
        socklen_t name_length = sizeof(name);
        if (getpeername(client, (struct sockaddr *)&name, &name_length) != 0) {
            _exit(15);
        }
        if (strcmp(name.sun_path, "/wnka-x11-test") != 0) _exit(16);

        close(client);
        _exit(0);
    }

    /* The client below never binds, so Linux reports only the address family
     * (addrlen == sizeof(sa_family_t)) and leaves no path.  Zero the buffer
     * first: the kernel is not required to write sun_path[] when the peer is
     * unnamed, and checking uninitialised stack bytes made this test flaky. */
    struct sockaddr_un remote;
    memset(&remote, 0, sizeof(remote));
    socklen_t remote_length = sizeof(remote);
    int connection = accept(listener, (struct sockaddr *)&remote,
                            &remote_length);
    if (connection < 0) return fail("accept");
    if (remote_length != sizeof(sa_family_t) ||
        remote.sun_family != AF_UNIX || remote.sun_path[0] != '\0') {
        errno = 0;
        return fail("accept-address");
    }

    char request[8];
    if (read_all(connection, request, 4) != 0) return fail("accept-read");
    if (memcmp(request, "ping", 4) != 0) return fail("accept-data");
    if (write_all(connection, "pong", 4) != 0) return fail("accept-write");
    close(connection);
    close(listener);

    int status = 0;
    if (waitpid(child, &status, 0) != child) return fail("waitpid");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("SOCKET-TEST-FAIL child-status=%d\n", status);
        return 1;
    }

    /* Abstract namespace: same in-kernel registry, no filesystem path. */
    int abstract_listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (abstract_listener < 0) return fail("abstract-socket");
    struct sockaddr_un abstract_address;
    memset(&abstract_address, 0, sizeof(abstract_address));
    abstract_address.sun_family = AF_UNIX;
    const char abstract_name[] = "wnka-abstract-test";
    abstract_address.sun_path[0] = '\0';
    memcpy(abstract_address.sun_path + 1, abstract_name, sizeof(abstract_name));
    socklen_t abstract_length =
        (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 +
                    sizeof(abstract_name));
    if (bind(abstract_listener, (struct sockaddr *)&abstract_address,
             abstract_length) != 0) {
        return fail("abstract-bind");
    }
    if (listen(abstract_listener, 1) != 0) return fail("abstract-listen");

    int abstract_client = socket(AF_UNIX, SOCK_STREAM, 0);
    if (abstract_client < 0) return fail("abstract-client");
    if (connect(abstract_client, (struct sockaddr *)&abstract_address,
                abstract_length) != 0) {
        return fail("abstract-connect");
    }
    int abstract_server = accept(abstract_listener, NULL, NULL);
    if (abstract_server < 0) return fail("abstract-accept");
    if (write_all(abstract_client, "abstract", 8) != 0) {
        return fail("abstract-write");
    }
    if (read_all(abstract_server, request, 8) != 0) {
        return fail("abstract-read");
    }
    if (memcmp(request, "abstract", 8) != 0) return fail("abstract-data");
    close(abstract_client);
    close(abstract_server);
    close(abstract_listener);

    printf("SOCKET-TEST-OK pair=1 poll=1 shutdown=1 listen=1 accept=1 "
           "abstract=1\n");
    return 0;
}
