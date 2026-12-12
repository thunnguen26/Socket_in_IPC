/*
 * log_server.cpp - Tien trinh nhan log qua Unix domain datagram socket.
 *
 * Moi datagram la mot ban ghi doc lap. Logger khong tham gia dieu khien chat:
 * chat_server chi sendto() cac dong log, neu logger khong chay thi chat van
 * hoat dong binh thuong.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include "chat_protocol.hpp"

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int signo)
{
    (void)signo;
    g_stop = 1;
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : LOG_SOCKET_PATH;
    struct sockaddr_un addr;
    struct sigaction sa;
    int fd;

    if (strlen(path) >= sizeof addr.sun_path) {
        fprintf(stderr, "log_server: socket path too long\n");
        return 1;
    }

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        fprintf(stderr, "log_server: socket: %s\n", strerror(errno));
        return 1;
    }

    if (unlink(path) < 0 && errno != ENOENT) {
        fprintf(stderr, "log_server: unlink %s: %s\n", path, strerror(errno));
        close(fd);
        return 1;
    }

    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        fprintf(stderr, "log_server: bind %s: %s\n", path, strerror(errno));
        close(fd);
        return 1;
    }

    printf("log_server: listening on %s (pid=%ld)\n", path, (long)getpid());
    fflush(stdout);

    while (!g_stop) {
        struct pollfd pfd;
        char buf[MAX_LOG_RECORD + 1];
        ssize_t n;
        int ready;

        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        ready = poll(&pfd, 1, 500);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "log_server: poll: %s\n", strerror(errno));
            break;
        }
        if (ready == 0)
            continue;

        n = recv(fd, buf, MAX_LOG_RECORD, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "log_server: recv: %s\n", strerror(errno));
            continue;
        }
        if (n == 0)
            continue;

        /* Mot datagram = mot ban ghi; cat bot neu vuot gioi han. */
        if ((size_t)n >= sizeof buf)
            n = (ssize_t)(sizeof buf - 1);
        buf[n] = '\0';
        if (n > 0 && buf[n - 1] != '\n') {
            printf("%s\n", buf);
        } else {
            printf("%s", buf);
        }
        fflush(stdout);
    }

    close(fd);
    if (unlink(path) < 0 && errno != ENOENT)
        fprintf(stderr, "log_server: unlink %s: %s\n", path, strerror(errno));
    printf("log_server: stopped\n");
    fflush(stdout);
    return 0;
}
