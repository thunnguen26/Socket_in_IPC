/*
 * chat_client.cpp - Client chat dung Unix stream socket.
 *
 * Client ket noi toi Unix socket mac dinh hoac IPv4 TCP theo tuy chon, gui
 * LOGIN, sau do dung poll() theo doi stdin va socket. Ho tro /msg va /send.
 */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include "chat_protocol.hpp"

#define RECEIVE_DIR "received"

/* Bo doc co buffer nho: vua doc dong giao thuc vua doc du lieu nhi phan. */
typedef struct {
    int fd;
    unsigned char buf[8192];
    size_t start;
    size_t end;
} reader_t;

/* Doc mot ky tu; -1 = EOF, -2 = loi. */
static int rd_getc(reader_t *r)
{
    for (;;) {
        ssize_t n;

        if (r->start < r->end)
            return (unsigned char)r->buf[r->start++];
        n = read(r->fd, r->buf, sizeof r->buf);
        if (n > 0) {
            r->start = 0;
            r->end = (size_t)n;
            continue;
        }
        if (n == 0)
            return -1;
        if (errno == EINTR)
            continue;
        return -2;
    }
}

/*
 * Doc mot dong (bo '\n' va '\r' cuoi). Tra ve 1 = co dong, 0 = EOF,
 * -1 = loi, -2 = dong qua dai (da bo phan con lai cua dong).
 */
static int rd_line(reader_t *r, char *out, size_t cap)
{
    size_t i = 0;
    int too_long = 0;

    for (;;) {
        int c = rd_getc(r);

        if (c == -1) {
            out[i] = '\0';
            return i > 0 ? 1 : 0;
        }
        if (c == -2) {
            out[i] = '\0';
            return -1;
        }
        if (c == '\n')
            break;
        if (i + 1 < cap)
            out[i++] = (char)c;
        else
            too_long = 1;
    }
    out[i] = '\0';
    if (i > 0 && out[i - 1] == '\r')
        out[--i] = '\0';
    return too_long ? -2 : 1;
}

/* Doc toi da n byte; tra ve so byte, 0 = EOF, -1 = loi. */
static ssize_t rd_read(reader_t *r, void *dst, size_t n)
{
    if (r->start < r->end) {
        size_t avail = r->end - r->start;
        size_t take = (n < avail) ? n : avail;

        memcpy(dst, r->buf + r->start, take);
        r->start += take;
        return (ssize_t)take;
    }
    for (;;) {
        ssize_t got = read(r->fd, dst, n);

        if (got >= 0)
            return got;
        if (errno == EINTR)
            continue;
        return -1;
    }
}

/* Con du lieu da buffer san sang de tach thanh dong hay khong. */
static int rd_has_line(const reader_t *r)
{
    return memchr(r->buf + r->start, '\n', r->end - r->start) != NULL;
}

static void write_all_file(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0;

    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);

        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
}

/* Bo qua size byte dang do (dung khi khong the luu file). */
static int drain_bytes(reader_t *r, unsigned long long size)
{
    unsigned char chunk[FILE_CHUNK];
    unsigned long long left = size;

    while (left > 0) {
        size_t want = sizeof chunk;
        ssize_t n;

        if (left < (unsigned long long)want)
            want = (size_t)left;
        n = rd_read(r, chunk, want);
        if (n < 0)
            return -1;
        if (n == 0)
            return -1;
        left -= (unsigned long long)n;
    }
    return 0;
}

/* Nhan mot file do server chuyen tiep: doc dung size byte va ghi vao received/. */
static int receive_file(reader_t *r, const char *sender_name,
                        const char *name, unsigned long long size)
{
    char path[MAX_FILENAME_LEN + 64];
    unsigned char chunk[FILE_CHUNK];
    unsigned long long left = size;
    int fd;

    printf("*** %s is sending file \"%s\" (%llu bytes)\n", sender_name, name,
           size);
    fflush(stdout);

    if (!ipc_valid_basename(name)) {
        printf("*** rejected file name \"%s\"; skipping %llu bytes\n", name,
               size);
        fflush(stdout);
        if (drain_bytes(r, size) < 0) {
            printf("*** connection closed during file transfer\n");
            return -1;
        }
        return 0;
    }

    if (mkdir(RECEIVE_DIR, 0777) < 0 && errno != EEXIST) {
        printf("*** cannot create %s/: %s\n", RECEIVE_DIR, strerror(errno));
        fflush(stdout);
        if (drain_bytes(r, size) < 0) {
            printf("*** connection closed during file transfer\n");
            return -1;
        }
        return 0;
    }

    snprintf(path, sizeof path, "%s/%s", RECEIVE_DIR, name);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    if (fd < 0) {
        printf("*** cannot open %s: %s\n", path, strerror(errno));
        fflush(stdout);
        if (drain_bytes(r, size) < 0) {
            printf("*** connection closed during file transfer\n");
            return -1;
        }
        return 0;
    }

    while (left > 0) {
        size_t want = sizeof chunk;
        ssize_t n;

        if (left < (unsigned long long)want)
            want = (size_t)left;
        n = rd_read(r, chunk, want);
        if (n < 0) {
            printf("*** read error during file transfer: %s\n",
                   strerror(errno));
            close(fd);
            unlink(path);
            return -1;
        }
        if (n == 0) {
            printf("*** connection closed during file transfer; "
                   "%llu of %llu bytes received, partial file removed\n",
                   size - left, size);
            close(fd);
            unlink(path);
            return -1;
        }
        write_all_file(fd, chunk, (size_t)n);
        left -= (unsigned long long)n;
    }

    close(fd);
    printf("*** saved %llu bytes to %s\n", size, path);
    fflush(stdout);
    return 0;
}

static int cmd_send_file(int sock, reader_t *r, const char *args,
                         const char *me)
{
    char receiver[MAX_NAME_LEN + 1];
    const char *space;
    const char *path;
    const char *base;
    struct stat st;
    unsigned long long size;
    char header[MAX_LINE + 1];
    char line[MAX_LINE + 1];
    size_t namelen;
    int in_fd;

    (void)me;

    while (*args == ' ')
        args++;
    space = strchr(args, ' ');
    if (space == NULL) {
        printf("Usage: /send <user> <path>\n");
        return 0;
    }
    namelen = (size_t)(space - args);
    if (namelen < 1 || namelen > MAX_NAME_LEN) {
        printf("Error: invalid receiver name\n");
        return 0;
    }
    memcpy(receiver, args, namelen);
    receiver[namelen] = '\0';
    path = space + 1;
    while (*path == ' ')
        path++;
    if (*path == '\0') {
        printf("Usage: /send <user> <path>\n");
        return 0;
    }

    if (stat(path, &st) < 0) {
        printf("Error: cannot open %s: %s\n", path, strerror(errno));
        return 0;
    }
    if (!S_ISREG(st.st_mode)) {
        printf("Error: %s is not a regular file\n", path);
        return 0;
    }
    if (st.st_size <= 0) {
        printf("Error: %s is empty\n", path);
        return 0;
    }
    size = (unsigned long long)st.st_size;
    if (size > (unsigned long long)MAX_FILE_SIZE) {
        printf("Error: file is too large (%llu bytes, max %lu bytes)\n", size,
               (unsigned long)MAX_FILE_SIZE);
        return 0;
    }

    base = ipc_basename(path);
    if (!ipc_valid_basename(base)) {
        printf("Error: invalid file name \"%s\"\n", base);
        return 0;
    }

    snprintf(header, sizeof header, "FILE|%s|%s|%llu\n", receiver, base, size);
    if (ipc_send_str(sock, header) < 0) {
        printf("*** cannot send file request: %s\n", strerror(errno));
        return -1;
    }

    /* Cho server chap nhan truoc khi gui noi dung nhi phan. */
    for (;;) {
        int rc = rd_line(r, line, sizeof line);

        if (rc == 0) {
            printf("*** server closed the connection\n");
            return -1;
        }
        if (rc == -1) {
            printf("*** connection error: %s\n", strerror(errno));
            return -1;
        }
        if (rc == -2)
            continue;
        if (strcmp(line, "OK|FILE") == 0)
            break;
        if (strncmp(line, "ERR|", 4) == 0) {
            printf("Error: %s\n", line + 4);
            return 0;
        }
        printf("<< %s\n", line);
    }

    in_fd = open(path, O_RDONLY);
    if (in_fd < 0) {
        printf("Error: cannot open %s: %s\n", path, strerror(errno));
        return 0;
    }

    {
        unsigned char chunk[FILE_CHUNK];
        unsigned long long sent = 0;

        while (sent < size) {
            size_t want = sizeof chunk;
            ssize_t n;

            if (size - sent < (unsigned long long)want)
                want = (size_t)(size - sent);
            n = read(in_fd, chunk, want);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                printf("*** read error on %s: %s\n", path, strerror(errno));
                close(in_fd);
                return -1;
            }
            if (n == 0)
                break;
            if (ipc_write_all(sock, chunk, (size_t)n) < 0) {
                printf("*** connection lost while sending file\n");
                close(in_fd);
                return -1;
            }
            sent += (unsigned long long)n;
        }
        close(in_fd);
        if (sent != size) {
            printf("*** file changed while sending (%llu of %llu bytes)\n",
                   sent, size);
            return -1;
        }
    }

    printf("*** sent \"%s\" (%llu bytes); waiting for server confirmation\n",
           base, size);
    fflush(stdout);
    return 0;
}

static int cmd_send_message(int sock, const char *args)
{
    char receiver[MAX_NAME_LEN + 1];
    const char *space;
    const char *content;
    char out[MAX_LINE + 1];
    size_t namelen;
    int n;

    while (*args == ' ')
        args++;
    space = strchr(args, ' ');
    if (space == NULL) {
        printf("Usage: /msg <username> <content>\n");
        return 0;
    }

    namelen = (size_t)(space - args);
    if (namelen > MAX_NAME_LEN) {
        printf("Error: invalid receiver name\n");
        return 0;
    }
    memcpy(receiver, args, namelen);
    receiver[namelen] = '\0';
    if (!ipc_valid_name(receiver)) {
        printf("Error: invalid receiver name\n");
        return 0;
    }

    content = space + 1;
    if (*content == '\0') {
        printf("Usage: /msg <username> <content>\n");
        return 0;
    }
    if (strlen(content) > MAX_DM_CONTENT) {
        printf("Error: private message too long (max %d bytes)\n",
               MAX_DM_CONTENT);
        return 0;
    }

    n = snprintf(out, sizeof out, "DM|%s|%s\n", receiver, content);
    if (n < 0 || (size_t)n > MAX_LINE) {
        printf("Error: private message too long (max %d bytes)\n",
               MAX_DM_CONTENT);
        return 0;
    }
    if (ipc_send_str(sock, out) < 0)
        return -1;
    return 0;
}

static int handle_server_line(reader_t *r, const char *line, const char *me)
{
    if (strcmp(line, "OK|LOGIN") == 0) {
        printf("Logged in as %s.\n", me);
        fflush(stdout);
        return 0;
    }
    if (strcmp(line, "OK|MSG") == 0)
        return 0;
    if (strncmp(line, "OK|DM|", 6) == 0) {
        printf("*** Private message sent to %s.\n", line + 6);
        fflush(stdout);
        return 0;
    }
    if (strcmp(line, "OK|FILE|DONE") == 0) {
        printf("*** File transfer complete.\n");
        fflush(stdout);
        return 0;
    }
    if (strncmp(line, "MSG|", 4) == 0) {
        const char *bar = strchr(line + 4, '|');

        if (bar != NULL)
            printf("%.*s: %s\n", (int)(bar - (line + 4)), line + 4, bar + 1);
        else
            printf("%s\n", line + 4);
        fflush(stdout);
        return 0;
    }
    if (strncmp(line, "DM|", 3) == 0) {
        const char *bar = strchr(line + 3, '|');

        if (bar != NULL)
            printf("*** Private message from %.*s: %s\n",
                   (int)(bar - (line + 3)), line + 3, bar + 1);
        else
            printf("*** malformed private message\n");
        fflush(stdout);
        return 0;
    }
    if (strncmp(line, "LIST|", 5) == 0) {
        if (line[5] == '\0')
            printf("Online: (nobody)\n");
        else
            printf("Online: %s\n", line + 5);
        fflush(stdout);
        return 0;
    }
    if (strncmp(line, "FILE|", 5) == 0) {
        char sender[MAX_NAME_LEN + 1];
        char name[MAX_FILENAME_LEN + 1];
        const char *p = line + 5;
        const char *bar = strchr(p, '|');
        unsigned long long size;
        char *end = NULL;
        size_t len;

        if (bar == NULL) {
            printf("*** malformed FILE announcement\n");
            return 0;
        }
        len = (size_t)(bar - p);
        if (len < 1 || len > MAX_NAME_LEN) {
            printf("*** malformed FILE announcement\n");
            return 0;
        }
        memcpy(sender, p, len);
        sender[len] = '\0';
        p = bar + 1;
        bar = strchr(p, '|');
        if (bar == NULL) {
            printf("*** malformed FILE announcement\n");
            return 0;
        }
        len = (size_t)(bar - p);
        if (len < 1 || len > MAX_FILENAME_LEN) {
            printf("*** malformed FILE announcement\n");
            return 0;
        }
        memcpy(name, p, len);
        name[len] = '\0';
        p = bar + 1;
        errno = 0;
        size = strtoull(p, &end, 10);
        if (errno != 0 || end == p || *end != '\0' || size == 0 ||
            size > (unsigned long long)MAX_FILE_SIZE) {
            printf("*** malformed FILE announcement\n");
            return 0;
        }
        return receive_file(r, sender, name, size);
    }
    if (strncmp(line, "ERR|", 4) == 0) {
        printf("Error: %s\n", line + 4);
        fflush(stdout);
        return 0;
    }

    printf("<< %s\n", line);
    fflush(stdout);
    return 0;
}

/* Tra ve 0 tiep tuc, 1 = thoat chuong trinh, -1 = mat ket noi. */
static int handle_input_line(int sock, reader_t *r, const char *line,
                            const char *me)
{
    char out[MAX_LINE + 1];
    int n;

    if (line[0] == '/') {
        if (strcmp(line, "/quit") == 0) {
            ipc_send_str(sock, "BYE\n");
            printf("*** Leaving chat.\n");
            fflush(stdout);
            return 1;
        }
        if (strcmp(line, "/list") == 0) {
            if (ipc_send_str(sock, "LIST\n") < 0)
                return -1;
            return 0;
        }
        if (strncmp(line, "/msg ", 5) == 0)
            return cmd_send_message(sock, line + 5);
        if (strcmp(line, "/msg") == 0) {
            printf("Usage: /msg <username> <content>\n");
            return 0;
        }
        if (strncmp(line, "/send ", 6) == 0)
            return cmd_send_file(sock, r, line + 6, me);
        if (strcmp(line, "/send") == 0) {
            printf("Usage: /send <user> <path>\n");
            return 0;
        }
        printf("Unknown command. Use /list, /msg <username> <content>, "
               "/quit, /send <user> <path>.\n");
        return 0;
    }

    if (line[0] == '\0')
        return 0;

    n = snprintf(out, sizeof out, "MSG|%s\n", line);
    if (n < 0 || (size_t)n > MAX_LINE) {
        printf("Error: message too long (max %d bytes)\n",
               MAX_MSG_CONTENT);
        return 0;
    }
    if (ipc_send_str(sock, out) < 0)
        return -1;
    return 0;
}

static int connect_to(const char *path)
{
    struct sockaddr_un addr;
    int fd;

    if (strlen(path) >= sizeof addr.sun_path) {
        fprintf(stderr, "chat_client: socket path too long\n");
        return -1;
    }

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "chat_client: socket: %s\n", strerror(errno));
        return -1;
    }

    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        fprintf(stderr, "chat_client: cannot connect to %s: %s\n", path,
                strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int parse_tcp_port(const char *text, unsigned short *port)
{
    char *end = NULL;
    long value;

    if (text == NULL || *text == '\0')
        return -1;
    errno = 0;
    value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' ||
        value < 1 || value > 65535)
        return -1;
    *port = (unsigned short)value;
    return 0;
}

static int connect_tcp(const char *host, unsigned short port)
{
    struct sockaddr_in addr;
    int fd;

    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        fprintf(stderr, "chat_client: invalid server IPv4 address: %s\n", host);
        return -1;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "chat_client: TCP socket: %s\n", strerror(errno));
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        fprintf(stderr, "chat_client: cannot connect to %s:%u: %s\n", host,
                (unsigned)port, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char **argv)
{
    const char *name;
    const char *path = CHAT_SOCKET_PATH;
    const char *tcp_host = NULL;
    unsigned short tcp_port = 0;
    reader_t reader;

    /* Khi stdout bi redirect ra file, van can thay tung dong ngay lap tuc. */
    setvbuf(stdout, NULL, _IOLBF, 0);
    char line[MAX_LINE + 1];
    char inbuf[MAX_LINE + 2];
    size_t inlen = 0;
    int sock;
    int done = 0;
    int tcp_mode = 0;

    if (argc > 1 && strcmp(argv[1], "--tcp") == 0) {
        if (argc != 5) {
            fprintf(stderr,
                    "Usage: %s <username> [socket_path]\n"
                    "       %s --tcp <server_ipv4> <port> <username>\n",
                    argv[0], argv[0]);
            return 2;
        }
        tcp_mode = 1;
        tcp_host = argv[2];
        if (parse_tcp_port(argv[3], &tcp_port) < 0) {
            fprintf(stderr, "chat_client: port must be between 1 and 65535\n");
            return 2;
        }
        name = argv[4];
    } else {
        if (argc < 2 || argc > 3) {
            fprintf(stderr,
                    "Usage: %s <username> [socket_path]\n"
                    "       %s --tcp <server_ipv4> <port> <username>\n",
                    argv[0], argv[0]);
            return 2;
        }
        name = argv[1];
        if (argc > 2)
            path = argv[2];
    }
    if (!ipc_valid_name(name)) {
        fprintf(stderr, "chat_client: invalid name \"%s\" "
                        "(1-15 letters, digits or _)\n", name);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);

    sock = tcp_mode ? connect_tcp(tcp_host, tcp_port) : connect_to(path);
    if (sock < 0)
        return 1;

    memset(&reader, 0, sizeof reader);
    reader.fd = sock;

    {
        char login[MAX_LINE + 1];

        snprintf(login, sizeof login, "LOGIN|%s\n", name);
        if (ipc_send_str(sock, login) < 0) {
            fprintf(stderr, "chat_client: cannot send LOGIN: %s\n",
                    strerror(errno));
            close(sock);
            return 1;
        }
    }

    /* Cho phan hoi dang nhap. */
    for (;;) {
        int rc = rd_line(&reader, line, sizeof line);

        if (rc == 0) {
            fprintf(stderr, "chat_client: server closed the connection\n");
            close(sock);
            return 1;
        }
        if (rc == -1) {
            fprintf(stderr, "chat_client: connection error: %s\n",
                    strerror(errno));
            close(sock);
            return 1;
        }
        if (rc == -2)
            continue;
        if (strncmp(line, "ERR|", 4) == 0) {
            printf("Error: %s\n", line + 4);
            close(sock);
            return 1;
        }
        if (handle_server_line(&reader, line, name) < 0) {
            close(sock);
            return 1;
        }
        if (strcmp(line, "OK|LOGIN") == 0)
            break;
    }

    printf("Type a message, /list, /msg <username> <content>, "
           "/send <user> <path>, or /quit.\n");
    fflush(stdout);

    while (!done) {
        struct pollfd pfds[2];
        int ready;

        /* Xu ly het cac dong da co san trong buffer truoc khi poll. */
        while (!done && rd_has_line(&reader)) {
            int rc = rd_line(&reader, line, sizeof line);

            if (rc == 1) {
                if (handle_server_line(&reader, line, name) < 0) {
                    done = 1;
                    break;
                }
            } else if (rc == 0) {
                printf("*** Server closed the connection.\n");
                done = 1;
                break;
            } else if (rc == -1) {
                printf("*** Connection error: %s\n", strerror(errno));
                done = 1;
                break;
            }
        }
        if (done)
            break;

        pfds[0].fd = STDIN_FILENO;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = sock;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        ready = poll(pfds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "chat_client: poll: %s\n", strerror(errno));
            break;
        }

        if (pfds[1].revents & (POLLIN | POLLHUP)) {
            int rc = rd_line(&reader, line, sizeof line);

            if (rc == 0) {
                printf("*** Server closed the connection.\n");
                break;
            }
            if (rc == -1) {
                printf("*** Connection error: %s\n", strerror(errno));
                break;
            }
            if (rc == 1 && handle_server_line(&reader, line, name) < 0)
                break;
            continue;
        }

        if (pfds[0].revents & (POLLIN | POLLHUP)) {
            char buf[512];
            ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
            size_t i;

            if (n == 0) {
                /* EOF tren stdin: thoat co trat tu. */
                ipc_send_str(sock, "BYE\n");
                printf("*** Leaving chat.\n");
                break;
            }
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            for (i = 0; i < (size_t)n; i++) {
                if (buf[i] == '\n') {
                    int rc;

                    if (inlen > 0 && inbuf[inlen - 1] == '\r')
                        inlen--;
                    inbuf[inlen] = '\0';
                    rc = handle_input_line(sock, &reader, inbuf, name);
                    inlen = 0;
                    if (rc > 0) {
                        done = 1;
                        break;
                    }
                    if (rc < 0) {
                        printf("*** Connection lost.\n");
                        done = 1;
                        break;
                    }
                } else if (buf[i] != '\r' || inlen > 0) {
                    if (inlen + 1 < sizeof inbuf)
                        inbuf[inlen++] = buf[i];
                    else {
                        printf("Error: input line too long\n");
                        inlen = 0;
                        /* Bo phan con lai cua dong qua dai. */
                        while (i + 1 < (size_t)n && buf[i] != '\n')
                            i++;
                    }
                }
            }
        }
    }

    close(sock);
    return 0;
}
