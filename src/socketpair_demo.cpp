/*
 * socketpair_demo.cpp - Minh hoa socketpair() + fork() cho IPC cha-con.
 *
 * socketpair(AF_UNIX, SOCK_STREAM, 0, sv) tao hai dau socket da ket noi san,
 * khong can bind/connect va khong co ten trong he thong file. Sau fork(),
 * moi tien trinh dong dau socket khong dung, trao doi hai chieu roi dong
 * descriptor va cha waitpid() de thu hoi tien trinh con.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* Gui du len byte; tra ve 0 khi thanh cong, -1 khi loi. */
static int write_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;

    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);

        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return -1;
    }
    return 0;
}

/* Doc mot thong diep ngan (toi da cap-1 byte) cho toi khi gap '\0' hoac EOF. */
static int read_message(int fd, char *buf, size_t cap)
{
    size_t len = 0;

    while (len + 1 < cap) {
        ssize_t n = read(fd, buf + len, cap - 1 - len);

        if (n > 0) {
            len += (size_t)n;
            buf[len] = '\0';
            if (memchr(buf, '\0', len) != NULL)
                return 0;
            continue;
        }
        if (n == 0)
            break;
        if (errno == EINTR)
            continue;
        return -1;
    }
    buf[len] = '\0';
    return 0;
}

static void child_run(int fd)
{
    char request[256];
    char reply[256];

    if (read_message(fd, request, sizeof request) < 0) {
        fprintf(stderr, "child (pid=%ld): read failed: %s\n", (long)getpid(),
                strerror(errno));
        _exit(1);
    }
    printf("child  (pid=%ld): received \"%s\"\n", (long)getpid(), request);
    fflush(stdout);

    snprintf(reply, sizeof reply, "reply from child pid=%ld",
             (long)getpid());
    if (write_all(fd, reply, strlen(reply) + 1) < 0) {
        fprintf(stderr, "child (pid=%ld): write failed: %s\n", (long)getpid(),
                strerror(errno));
        _exit(1);
    }
    close(fd);
    _exit(0);
}

int main(void)
{
    int sv[2];
    pid_t pid;
    char request[256];
    char reply[256];
    int status;

    /* Line-buffered de buffer cua cha khong bi copy sang con qua fork(). */
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        fprintf(stderr, "socketpair: %s\n", strerror(errno));
        return 1;
    }
    printf("parent (pid=%ld): socketpair() created fd %d and fd %d\n",
           (long)getpid(), sv[0], sv[1]);

    pid = fork();
    if (pid < 0) {
        fprintf(stderr, "fork: %s\n", strerror(errno));
        close(sv[0]);
        close(sv[1]);
        return 1;
    }

    if (pid == 0) {
        /* Tien trinh con: chi dung sv[1]. */
        close(sv[0]);
        child_run(sv[1]);
        /* khong quay lai */
    }

    /* Tien trinh cha: chi dung sv[0]. */
    close(sv[1]);

    snprintf(request, sizeof request, "request from parent pid=%ld",
             (long)getpid());
    printf("parent (pid=%ld): sending \"%s\" to child pid=%ld\n",
           (long)getpid(), request, (long)pid);
    fflush(stdout);

    if (write_all(sv[0], request, strlen(request) + 1) < 0) {
        fprintf(stderr, "parent: write failed: %s\n", strerror(errno));
        close(sv[0]);
        waitpid(pid, NULL, 0);
        return 1;
    }

    if (read_message(sv[0], reply, sizeof reply) < 0) {
        fprintf(stderr, "parent: read failed: %s\n", strerror(errno));
        close(sv[0]);
        waitpid(pid, NULL, 0);
        return 1;
    }
    printf("parent (pid=%ld): received \"%s\"\n", (long)getpid(), reply);
    fflush(stdout);

    close(sv[0]);

    for (;;) {
        pid_t r = waitpid(pid, &status, 0);

        if (r == pid)
            break;
        if (r < 0 && errno == EINTR)
            continue;
        fprintf(stderr, "waitpid: %s\n", strerror(errno));
        return 1;
    }

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        printf("parent: child exited normally with status 0\n");
        fflush(stdout);
        return 0;
    }

    fprintf(stderr, "parent: child did not exit normally\n");
    return 1;
}
