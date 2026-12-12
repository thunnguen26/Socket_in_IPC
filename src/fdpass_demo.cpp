/*
 * fdpass_demo.cpp - (Mo rong) Gui mot file descriptor qua Unix socket
 * bang sendmsg()/recvmsg() va SCM_RIGHTS.
 *
 * Luu y: descriptor duoc chuyen la tham chieu toi open file description,
 * khong phai noi dung file. Hai descriptor o hai tien trinh cung tro toi mot
 * open file description nen chung chia se offset. Demo nay doc lap, khong
 * ghép vao chat.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define DEMO_TEXT "fdpass demo: noi dung doc tu file da mo\n"

/* Gui 1 byte du lieu kem descriptor fd qua SCM_RIGHTS. */
static int send_fd(int sock, int fd)
{
    struct msghdr msg;
    struct iovec iov;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } control;
    struct cmsghdr *cmsg;
    char byte = 'F';

    memset(&msg, 0, sizeof msg);
    memset(&control, 0, sizeof control);

    iov.iov_base = &byte;
    iov.iov_len = 1;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof control.buf;

    cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cmsg), &fd, sizeof fd);

    if (sendmsg(sock, &msg, MSG_NOSIGNAL) < 0)
        return -1;
    return 0;
}

/* Nhan 1 byte du lieu va descriptor di kem. Tra ve fd hoac -1. */
static int recv_fd(int sock)
{
    struct msghdr msg;
    struct iovec iov;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } control;
    struct cmsghdr *cmsg;
    char byte;
    ssize_t n;
    int fd = -1;

    for (;;) {
        memset(&msg, 0, sizeof msg);
        memset(&control, 0, sizeof control);

        iov.iov_base = &byte;
        iov.iov_len = 1;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control.buf;
        msg.msg_controllen = sizeof control.buf;

        n = recvmsg(sock, &msg, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = EPIPE;
            return -1;
        }
        break;
    }

    for (cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL;
         cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
            if (cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
                memcpy(&fd, CMSG_DATA(cmsg), sizeof fd);
                break;
            }
        }
    }

    if (fd < 0)
        errno = EINVAL;
    return fd;
}

static void child_run(int sock)
{
    char buf[256];
    int received;
    ssize_t n;

    received = recv_fd(sock);
    if (received < 0) {
        fprintf(stderr, "child (pid=%ld): recvmsg: %s\n", (long)getpid(),
                strerror(errno));
        _exit(1);
    }
    printf("child  (pid=%ld): received descriptor %d via SCM_RIGHTS\n",
           (long)getpid(), received);

    n = read(received, buf, sizeof buf - 1);
    if (n < 0) {
        fprintf(stderr, "child (pid=%ld): read: %s\n", (long)getpid(),
                strerror(errno));
        close(received);
        _exit(1);
    }
    buf[n] = '\0';
    printf("child  (pid=%ld): content = \"%s\"\n", (long)getpid(), buf);
    fflush(stdout);

    close(received);
    close(sock);
    _exit(0);
}

int main(void)
{
    int sv[2];
    char path[128];
    pid_t pid;
    int file_fd;
    int status;

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        fprintf(stderr, "socketpair: %s\n", strerror(errno));
        return 1;
    }

    snprintf(path, sizeof path, "/tmp/fdpass-demo-%ld.txt", (long)getpid());
    file_fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (file_fd < 0) {
        fprintf(stderr, "open %s: %s\n", path, strerror(errno));
        close(sv[0]);
        close(sv[1]);
        return 1;
    }
    if (write(file_fd, DEMO_TEXT, strlen(DEMO_TEXT)) < 0) {
        fprintf(stderr, "write: %s\n", strerror(errno));
        close(file_fd);
        close(sv[0]);
        close(sv[1]);
        unlink(path);
        return 1;
    }
    if (lseek(file_fd, 0, SEEK_SET) < 0) {
        fprintf(stderr, "lseek: %s\n", strerror(errno));
        close(file_fd);
        close(sv[0]);
        close(sv[1]);
        unlink(path);
        return 1;
    }

    pid = fork();
    if (pid < 0) {
        fprintf(stderr, "fork: %s\n", strerror(errno));
        close(file_fd);
        close(sv[0]);
        close(sv[1]);
        unlink(path);
        return 1;
    }

    if (pid == 0) {
        close(sv[0]);
        close(file_fd); /* con khong dung descriptor goc, chi nhan ban sao */
        child_run(sv[1]);
        /* khong quay lai */
    }

    close(sv[1]);

    printf("parent (pid=%ld): opened %s as fd %d, sending fd to child pid=%ld\n",
           (long)getpid(), path, file_fd, (long)pid);
    fflush(stdout);

    if (send_fd(sv[0], file_fd) < 0) {
        fprintf(stderr, "parent: sendmsg: %s\n", strerror(errno));
        close(file_fd);
        close(sv[0]);
        waitpid(pid, NULL, 0);
        unlink(path);
        return 1;
    }

    close(file_fd);
    close(sv[0]);

    for (;;) {
        pid_t r = waitpid(pid, &status, 0);

        if (r == pid)
            break;
        if (r < 0 && errno == EINTR)
            continue;
        fprintf(stderr, "waitpid: %s\n", strerror(errno));
        unlink(path);
        return 1;
    }

    unlink(path);

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        printf("parent: child exited normally with status 0\n");
        fflush(stdout);
        return 0;
    }
    fprintf(stderr, "parent: child did not exit normally\n");
    return 1;
}
