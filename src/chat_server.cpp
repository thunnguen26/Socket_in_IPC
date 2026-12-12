/*
 * chat_server.cpp - Server chat mot tien trinh, nhieu client, dung poll().
 *
 * Mo hinh:
 *   - Mac dinh: socket(AF_UNIX, SOCK_STREAM); tuy chon: IPv4 TCP.
 *   - poll() theo doi listener va tat ca client trong cung mot vong lap.
 *   - Moi client co buffer rieng de ghep cac dong giao thuc.
 *   - Log duoc gui bang Unix datagram socket toi log_server (khong bat buoc
 *     phai co logger thi server moi chay).
 *
 * Che do TCP la mo rong cho demo hai may; Unix socket van la mac dinh.
 * Phan mo rong gui file: mot luot truyen toan he thong, toi da 5 MiB.
 * Sau khi server chap nhan, nguoi gui chuyen dung so byte nhi phan da khai
 * bao va server chuyen tiep cac byte do cho nguoi nhan.
 */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "chat_protocol.hpp"

#define LISTEN_BACKLOG 16
#define POLL_TIMEOUT_MS 500

typedef struct {
    int fd;                              /* -1 nghia la slot trong */
    int logged_in;
    char name[MAX_NAME_LEN + 1];
    char inbuf[MAX_LINE + 2];            /* buffer rieng cua client */
    size_t inlen;
    int sending_file;                    /* dang o che do du lieu nhi phan */
} client_t;

typedef struct {
    int active;
    int sender;                          /* slot cua nguoi gui */
    int receiver;                        /* slot cua nguoi nhan */
    unsigned long long remaining;        /* so byte con lai phai chuyen */
    unsigned long long size;
    char filename[MAX_FILENAME_LEN + 1];
    char sender_name[MAX_NAME_LEN + 1];
} transfer_t;

typedef struct {
    int listen_fd;
    int log_fd;
    int log_warned;
    const char *socket_path;
    struct sockaddr_un log_addr;
    socklen_t log_addrlen;
    client_t clients[MAX_CLIENTS];
    transfer_t transfer;
} server_t;

static server_t g_srv;
static volatile sig_atomic_t g_stop = 0;

static void on_signal(int signo)
{
    (void)signo;
    g_stop = 1;
}

/* Ghi mot dong log co timestamp ra logger qua datagram; loi khong lam chet. */
static void log_event(const char *fmt, ...)
{
    char msg[MAX_LOG_RECORD - 48];
    char line[MAX_LOG_RECORD];
    char stamp[32];
    struct tm tm_now;
    time_t now;
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;

    now = time(NULL);
    if (localtime_r(&now, &tm_now) == NULL)
        snprintf(stamp, sizeof stamp, "--:--:--");
    else
        strftime(stamp, sizeof stamp, "%H:%M:%S", &tm_now);

    snprintf(line, sizeof line, "[%s] %s\n", stamp, msg);

    if (g_srv.log_fd < 0)
        return;

    if (sendto(g_srv.log_fd, line, strlen(line), MSG_NOSIGNAL | MSG_DONTWAIT,
               (struct sockaddr *)&g_srv.log_addr, g_srv.log_addrlen) < 0) {
        if (!g_srv.log_warned) {
            fprintf(stderr, "chat_server: cannot send log datagram to %s: %s "
                            "(chat van chay tiep)\n",
                    LOG_SOCKET_PATH, strerror(errno));
            fflush(stderr);
            g_srv.log_warned = 1;
        }
    }
}

static int send_line(int fd, const char *fmt, ...)
{
    char buf[MAX_LINE + 2];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0)
        return -1;
    if ((size_t)n >= sizeof buf)
        n = (int)sizeof buf - 1;
    return ipc_send_str(fd, buf);
}

static void client_clear(client_t *c)
{
    c->fd = -1;
    c->logged_in = 0;
    c->name[0] = '\0';
    c->inlen = 0;
    c->sending_file = 0;
}

/*
 * Dong mot client. Neu client nay dang tham gia luot truyen file thi huy
 * luot truyen va dong ca phia con lai, vi khong the chen dong thong bao vao
 * giua luong du lieu nhi phan ma khong lam hong file.
 */
static void client_close(server_t *s, int slot, const char *reason)
{
    client_t *c = &s->clients[slot];

    if (c->fd < 0)
        return;

    if (s->transfer.active &&
        (s->transfer.sender == slot || s->transfer.receiver == slot)) {
        int other = (s->transfer.sender == slot) ? s->transfer.receiver
                                                 : s->transfer.sender;

        s->transfer.active = 0;
        log_event("file transfer aborted (%llu byte con lai)",
                  s->transfer.remaining);
        if (other >= 0 && s->clients[other].fd >= 0) {
            char other_name[MAX_NAME_LEN + 1];

            snprintf(other_name, sizeof other_name, "%s",
                     s->clients[other].logged_in ? s->clients[other].name
                                                 : "(not logged in)");
            close(s->clients[other].fd);
            client_clear(&s->clients[other]);
            log_event("client %s disconnected: file transfer aborted",
                      other_name);
        }
    }

    if (c->logged_in)
        log_event("client %s disconnected: %s", c->name, reason);
    else
        log_event("client fd=%d disconnected: %s", c->fd, reason);

    close(c->fd);
    client_clear(c);
}

/* Phat mot dong cho cac client da dang nhap, tru except_slot. */
static void broadcast_line(server_t *s, int except_slot, const char *fmt, ...)
{
    char line[MAX_LINE + 2];
    va_list ap;
    int i;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof line)
        return;

    for (i = 0; i < MAX_CLIENTS; i++) {
        if (i == except_slot || s->clients[i].fd < 0 ||
            !s->clients[i].logged_in)
            continue;
        /* Khong chen dong moi vao giua luong file dang truyen. */
        if (s->transfer.active &&
            (s->transfer.sender == i || s->transfer.receiver == i))
            continue;
        if (ipc_send_str(s->clients[i].fd, line) < 0)
            client_close(s, i, "send failed");
    }
}

static int find_client_by_name(server_t *s, const char *name)
{
    int i;

    for (i = 0; i < MAX_CLIENTS; i++) {
        if (s->clients[i].fd >= 0 && s->clients[i].logged_in &&
            strcmp(s->clients[i].name, name) == 0)
            return i;
    }
    return -1;
}

/* Hoan tat luot truyen file: thong bao cho nguoi gui. */
static void transfer_finish(server_t *s)
{
    int sender = s->transfer.sender;
    unsigned long long size = s->transfer.size;
    char filename[MAX_FILENAME_LEN + 1];

    snprintf(filename, sizeof filename, "%s", s->transfer.filename);
    s->transfer.active = 0;
    if (sender >= 0 && s->clients[sender].fd >= 0) {
        s->clients[sender].sending_file = 0;
        if (send_line(s->clients[sender].fd, "OK|FILE|DONE\n") < 0)
            client_close(s, sender, "send failed");
    }
    log_event("file %s (%llu byte) relayed successfully", filename, size);
}

/*
 * Chuyen tiep du lieu nhi phan tu nguoi gui sang nguoi nhan.
 * *used duoc dat thanh so byte da tieu thu khoi buffer cua nguoi gui.
 * Tra ve 0 khi tiep tuc duoc, -1 khi client da bi dong.
 */
static int handle_file_data(server_t *s, int slot, const unsigned char *data,
                            size_t len, size_t *used)
{
    unsigned long long take;

    *used = 0;
    if (!s->transfer.active || s->transfer.sender != slot) {
        /* Khong co luot truyen: du lieu nay la rac, bo qua. */
        *used = len;
        return 0;
    }

    take = (unsigned long long)len;
    if (take > s->transfer.remaining)
        take = s->transfer.remaining;

    if (ipc_write_all(s->clients[s->transfer.receiver].fd, data,
                      (size_t)take) < 0) {
        client_close(s, s->transfer.receiver, "file relay failed");
        if (s->clients[slot].fd >= 0)
            client_close(s, slot, "file transfer aborted");
        return -1;
    }

    s->transfer.remaining -= take;
    *used = (size_t)take;

    if (s->transfer.remaining == 0)
        transfer_finish(s);
    return 0;
}

static int parse_size(const char *text, unsigned long long *out)
{
    char *end = NULL;
    unsigned long long value;

    if (text == NULL || *text == '\0')
        return -1;
    if (*text < '0' || *text > '9')
        return -1;
    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0')
        return -1;
    *out = value;
    return 0;
}

/* FILE|nguoi_nhan|ten_file|kich_thuoc */
static void handle_file_command(server_t *s, int slot, const char *line)
{
    client_t *c = &s->clients[slot];
    const char *rest;
    const char *bar;
    char receiver_name[MAX_NAME_LEN + 1];
    char filename[MAX_FILENAME_LEN + 1];
    unsigned long long size;
    size_t len;
    int receiver;

    /* line da co tien to "FILE|" */
    rest = line + 5;

    bar = strchr(rest, '|');
    if (bar == NULL) {
        send_line(c->fd, "ERR|malformed FILE command\n");
        return;
    }
    len = (size_t)(bar - rest);
    if (len < 1 || len > MAX_NAME_LEN) {
        send_line(c->fd, "ERR|invalid receiver name\n");
        return;
    }
    memcpy(receiver_name, rest, len);
    receiver_name[len] = '\0';
    rest = bar + 1;

    bar = strchr(rest, '|');
    if (bar == NULL) {
        send_line(c->fd, "ERR|malformed FILE command\n");
        return;
    }
    len = (size_t)(bar - rest);
    if (len < 1 || len > MAX_FILENAME_LEN) {
        send_line(c->fd, "ERR|invalid file name\n");
        return;
    }
    memcpy(filename, rest, len);
    filename[len] = '\0';
    rest = bar + 1;

    if (!ipc_valid_name(receiver_name)) {
        send_line(c->fd, "ERR|invalid receiver name\n");
        return;
    }
    if (!ipc_valid_basename(filename)) {
        send_line(c->fd, "ERR|invalid file name\n");
        return;
    }
    if (parse_size(rest, &size) < 0 || size == 0 ||
        size > (unsigned long long)MAX_FILE_SIZE) {
        send_line(c->fd, "ERR|invalid or too large file size\n");
        return;
    }
    if (s->transfer.active) {
        send_line(c->fd, "ERR|another file transfer is in progress\n");
        return;
    }
    receiver = find_client_by_name(s, receiver_name);
    if (receiver < 0) {
        send_line(c->fd, "ERR|receiver is not online\n");
        return;
    }
    if (receiver == slot) {
        send_line(c->fd, "ERR|cannot send a file to yourself\n");
        return;
    }

    s->transfer.active = 1;
    s->transfer.sender = slot;
    s->transfer.receiver = receiver;
    s->transfer.remaining = size;
    s->transfer.size = size;
    snprintf(s->transfer.filename, sizeof s->transfer.filename, "%s",
             filename);
    snprintf(s->transfer.sender_name, sizeof s->transfer.sender_name, "%s",
             c->name);
    c->sending_file = 1;

    if (send_line(c->fd, "OK|FILE\n") < 0) {
        client_close(s, slot, "send failed");
        return;
    }
    if (send_line(s->clients[receiver].fd, "FILE|%s|%s|%llu\n",
                  s->transfer.sender_name, filename, size) < 0) {
        client_close(s, receiver, "send failed");
        return;
    }
    log_event("file transfer start: %s -> %s, %s, %llu byte", c->name,
              receiver_name, filename, size);
}

/* DM|nguoi_nhan|noi_dung; noi_dung la phan con lai, co the chua '|'. */
static void handle_dm_command(server_t *s, int slot, const char *line)
{
    client_t *c = &s->clients[slot];
    const char *recipient_start = line + 3;
    const char *bar = strchr(recipient_start, '|');
    char recipient_name[MAX_NAME_LEN + 1];
    size_t name_len;
    const char *content;
    int recipient;

    if (bar == NULL) {
        send_line(c->fd, "ERR|malformed DM command\n");
        return;
    }
    name_len = (size_t)(bar - recipient_start);
    if (name_len < 1 || name_len > MAX_NAME_LEN) {
        send_line(c->fd, "ERR|invalid receiver name\n");
        return;
    }
    memcpy(recipient_name, recipient_start, name_len);
    recipient_name[name_len] = '\0';
    if (!ipc_valid_name(recipient_name)) {
        send_line(c->fd, "ERR|invalid receiver name\n");
        return;
    }

    content = bar + 1;
    if (*content == '\0') {
        send_line(c->fd, "ERR|missing message content\n");
        return;
    }
    if (strlen(content) > MAX_DM_CONTENT) {
        send_line(c->fd, "ERR|message too long\n");
        return;
    }
    if (strcmp(recipient_name, c->name) == 0) {
        send_line(c->fd, "ERR|cannot send a private message to yourself\n");
        return;
    }
    recipient = find_client_by_name(s, recipient_name);
    if (recipient < 0) {
        send_line(c->fd, "ERR|receiver is not online\n");
        return;
    }
    if (s->transfer.active &&
        (s->transfer.sender == slot || s->transfer.receiver == slot ||
         s->transfer.sender == recipient ||
         s->transfer.receiver == recipient)) {
        send_line(c->fd, "ERR|user is busy with a file transfer\n");
        return;
    }
    if (send_line(s->clients[recipient].fd, "DM|%s|%s\n", c->name,
                  content) < 0) {
        client_close(s, recipient, "send failed");
        send_line(c->fd, "ERR|receiver is not online\n");
        return;
    }
    if (send_line(c->fd, "OK|DM|%s\n", recipient_name) < 0) {
        client_close(s, slot, "send failed");
        return;
    }
    log_event("private message: %s -> %s (%u byte)", c->name,
              recipient_name, (unsigned)strlen(content));
}

static void handle_command(server_t *s, int slot, const char *line)
{
    client_t *c = &s->clients[slot];
    char cmd[16];
    const char *args = "";
    const char *bar;
    size_t clen;

    bar = strchr(line, '|');
    clen = (bar != NULL) ? (size_t)(bar - line) : strlen(line);
    if (clen == 0 || clen >= sizeof cmd) {
        send_line(c->fd, "ERR|unknown command\n");
        return;
    }
    memcpy(cmd, line, clen);
    cmd[clen] = '\0';
    if (bar != NULL)
        args = bar + 1;

    if (strcmp(cmd, "LOGIN") == 0) {
        if (c->logged_in) {
            send_line(c->fd, "ERR|already logged in\n");
            return;
        }
        if (!ipc_valid_name(args)) {
            send_line(c->fd, "ERR|invalid name (1-15 letters, digits, _)\n");
            return;
        }
        if (find_client_by_name(s, args) >= 0) {
            send_line(c->fd, "ERR|name is already in use\n");
            return;
        }
        snprintf(c->name, sizeof c->name, "%s", args);
        c->logged_in = 1;
        if (send_line(c->fd, "OK|LOGIN\n") < 0) {
            client_close(s, slot, "send failed");
            return;
        }
        log_event("login: %s", c->name);
        return;
    }

    if (strcmp(cmd, "BYE") == 0) {
        log_event("bye: %s", c->logged_in ? c->name : "(not logged in)");
        client_close(s, slot, "client sent BYE");
        return;
    }

    if (!c->logged_in) {
        send_line(c->fd, "ERR|login required first\n");
        return;
    }

    if (strcmp(cmd, "MSG") == 0) {
        if (strlen(args) > MAX_MSG_CONTENT) {
            send_line(c->fd, "ERR|message too long\n");
            return;
        }
        if (send_line(c->fd, "OK|MSG\n") < 0) {
            client_close(s, slot, "send failed");
            return;
        }
        log_event("message from %s (%u byte)", c->name,
                  (unsigned)strlen(args));
        broadcast_line(s, slot, "MSG|%s|%s\n", c->name, args);
        return;
    }

    if (strcmp(cmd, "DM") == 0) {
        handle_dm_command(s, slot, line);
        return;
    }

    if (strcmp(cmd, "LIST") == 0) {
        char list[MAX_LINE];
        size_t used;
        int i;

        used = (size_t)snprintf(list, sizeof list, "LIST|");
        for (i = 0; i < MAX_CLIENTS; i++) {
            if (s->clients[i].fd < 0 || !s->clients[i].logged_in)
                continue;
            if (used > 5)
                list[used++] = ',';
            snprintf(list + used, sizeof list - used, "%s",
                     s->clients[i].name);
            used = strlen(list);
        }
        if (send_line(c->fd, "%s\n", list) < 0)
            client_close(s, slot, "send failed");
        return;
    }

    if (strcmp(cmd, "FILE") == 0) {
        handle_file_command(s, slot, line);
        return;
    }

    send_line(c->fd, "ERR|unknown command\n");
}

/*
 * Xu ly buffer cua mot client: tach tung dong lenh, hoac chuyen tiep du lieu
 * file khi client dang la nguoi gui trong mot luot truyen.
 */
static void client_consume(server_t *s, int slot)
{
    client_t *c = &s->clients[slot];
    size_t off = 0;

    for (;;) {
        char *nl;
        size_t linelen;
        char line[MAX_LINE + 1];

        if (c->fd < 0)
            break;

        if (c->sending_file && s->transfer.active &&
            s->transfer.sender == slot) {
            size_t used = 0;

            if (c->inlen > off) {
                if (handle_file_data(s, slot,
                                     (const unsigned char *)c->inbuf + off,
                                     c->inlen - off, &used) < 0) {
                    off = c->inlen;
                    break;
                }
                off += used;
            }
            if (!s->transfer.active)
                c->sending_file = 0;
            if (used == 0)
                break;
            continue;
        }

        nl = static_cast<char *>(memchr(c->inbuf + off, '\n',
                                        c->inlen - off));
        if (nl == NULL) {
            /* Chua du mot dong; neu da cham gioi han thi tu choi. */
            if (c->inlen - off >= MAX_LINE) {
                send_line(c->fd, "ERR|line too long\n");
                client_close(s, slot, "line too long");
            }
            break;
        }

        linelen = (size_t)(nl - (c->inbuf + off));
        if (linelen > 0 && c->inbuf[off + linelen - 1] == '\r')
            linelen--;
        if (linelen >= MAX_LINE) {
            send_line(c->fd, "ERR|line too long\n");
            client_close(s, slot, "line too long");
            break;
        }
        memcpy(line, c->inbuf + off, linelen);
        line[linelen] = '\0';
        off = (size_t)(nl - c->inbuf) + 1;
        handle_command(s, slot, line);
    }

    if (c->fd >= 0 && off > 0) {
        memmove(c->inbuf, c->inbuf + off, c->inlen - off);
        c->inlen -= off;
    }
}

static void client_read(server_t *s, int slot)
{
    client_t *c = &s->clients[slot];
    size_t space = sizeof c->inbuf - c->inlen;
    ssize_t n;

    if (space == 0) {
        send_line(c->fd, "ERR|line too long\n");
        client_close(s, slot, "line too long");
        return;
    }

    n = read(c->fd, c->inbuf + c->inlen, space);
    if (n > 0) {
        c->inlen += (size_t)n;
        client_consume(s, slot);
        return;
    }
    if (n == 0) {
        client_close(s, slot, "closed by peer");
        return;
    }
    if (errno == EINTR)
        return;
    client_close(s, slot, strerror(errno));
}

static void accept_client(server_t *s)
{
    int fd;
    int slot;
    int i;

    fd = accept(s->listen_fd, NULL, NULL);
    if (fd < 0) {
        if (errno == EINTR || errno == ECONNABORTED)
            return;
        fprintf(stderr, "chat_server: accept: %s\n", strerror(errno));
        return;
    }

    slot = -1;
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (s->clients[i].fd < 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        send_line(fd, "ERR|server is full\n");
        close(fd);
        log_event("connection rejected: server full");
        return;
    }

    client_clear(&s->clients[slot]);
    s->clients[slot].fd = fd;
    log_event("connection accepted (fd=%d, slot=%d)", fd, slot);
}

static int setup_listener(server_t *s, const char *path)
{
    struct sockaddr_un addr;
    int fd;

    if (strlen(path) >= sizeof addr.sun_path) {
        fprintf(stderr, "chat_server: socket path too long\n");
        return -1;
    }

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "chat_server: socket: %s\n", strerror(errno));
        return -1;
    }

    /* Xoa socket path cu cua chinh ung dung de co the khoi dong lai. */
    if (unlink(path) < 0 && errno != ENOENT) {
        fprintf(stderr, "chat_server: unlink %s: %s\n", path,
                strerror(errno));
        close(fd);
        return -1;
    }

    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        fprintf(stderr, "chat_server: bind %s: %s\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0) {
        fprintf(stderr, "chat_server: listen: %s\n", strerror(errno));
        close(fd);
        unlink(path);
        return -1;
    }

    s->listen_fd = fd;
    s->socket_path = path;
    return 0;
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

static int setup_tcp_listener(server_t *s, const char *bind_ip,
                              unsigned short port)
{
    struct sockaddr_in addr;
    int reuse = 1;
    int fd;

    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "chat_server: invalid IPv4 bind address: %s\n",
                bind_ip);
        return -1;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "chat_server: TCP socket: %s\n", strerror(errno));
        return -1;
    }
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse) < 0) {
        fprintf(stderr, "chat_server: setsockopt(SO_REUSEADDR): %s\n",
                strerror(errno));
        close(fd);
        return -1;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        fprintf(stderr, "chat_server: TCP bind %s:%u: %s\n", bind_ip,
                (unsigned)port, strerror(errno));
        close(fd);
        return -1;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0) {
        fprintf(stderr, "chat_server: TCP listen: %s\n", strerror(errno));
        close(fd);
        return -1;
    }

    s->listen_fd = fd;
    s->socket_path = NULL;
    return 0;
}

static int setup_logger_socket(server_t *s, const char *path)
{
    struct sockaddr_un addr;

    if (strlen(path) >= sizeof addr.sun_path) {
        fprintf(stderr, "chat_server: log socket path too long\n");
        return 0; /* khong co logger van chay duoc */
    }

    s->log_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (s->log_fd < 0) {
        fprintf(stderr, "chat_server: log socket: %s (tiep tuc khong log)\n",
                strerror(errno));
        s->log_fd = -1;
        return 0;
    }

    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    memcpy(&s->log_addr, &addr, sizeof addr);
    s->log_addrlen = (socklen_t)sizeof addr;
    return 0;
}

static void cleanup(server_t *s)
{
    char stamp[32];
    struct tm tm_now;
    time_t now;
    int i;

    log_event("server stopping");

    for (i = 0; i < MAX_CLIENTS; i++) {
        if (s->clients[i].fd >= 0) {
            close(s->clients[i].fd);
            client_clear(&s->clients[i]);
        }
    }
    if (s->listen_fd >= 0) {
        close(s->listen_fd);
        s->listen_fd = -1;
    }
    if (s->socket_path != NULL) {
        if (unlink(s->socket_path) < 0 && errno != ENOENT)
            fprintf(stderr, "chat_server: unlink %s: %s\n", s->socket_path,
                    strerror(errno));
    }
    if (s->log_fd >= 0) {
        close(s->log_fd);
        s->log_fd = -1;
    }

    now = time(NULL);
    if (localtime_r(&now, &tm_now) != NULL) {
        strftime(stamp, sizeof stamp, "%H:%M:%S", &tm_now);
        printf("[%s] chat_server stopped\n", stamp);
    } else {
        printf("chat_server stopped\n");
    }
    fflush(stdout);
}

int main(int argc, char **argv)
{
    server_t *s = &g_srv;
    const char *chat_path = CHAT_SOCKET_PATH;
    const char *log_path = LOG_SOCKET_PATH;
    const char *tcp_bind_ip = NULL;
    const char *tcp_port_text = NULL;
    unsigned short tcp_port = 0;
    struct sigaction sa;
    int tcp_mode = 0;
    int i;

    if (argc > 1 && strcmp(argv[1], "--tcp") == 0) {
        if (argc < 4 || argc > 5) {
            fprintf(stderr,
                    "Usage: %s [unix_socket_path [log_socket_path]]\n"
                    "       %s --tcp <bind_ipv4> <port> [log_socket_path]\n",
                    argv[0], argv[0]);
            return 2;
        }
        tcp_mode = 1;
        tcp_bind_ip = argv[2];
        tcp_port_text = argv[3];
        if (argc == 5)
            log_path = argv[4];
        if (parse_tcp_port(tcp_port_text, &tcp_port) < 0) {
            fprintf(stderr, "chat_server: port must be between 1 and 65535\n");
            return 2;
        }
    } else {
        if (argc > 3) {
            fprintf(stderr,
                    "Usage: %s [unix_socket_path [log_socket_path]]\n"
                    "       %s --tcp <bind_ipv4> <port> [log_socket_path]\n",
                    argv[0], argv[0]);
            return 2;
        }
        if (argc > 1)
            chat_path = argv[1];
        if (argc > 2)
            log_path = argv[2];
    }

    memset(s, 0, sizeof *s);
    s->listen_fd = -1;
    s->log_fd = -1;
    s->transfer.active = 0;
    for (i = 0; i < MAX_CLIENTS; i++)
        client_clear(&s->clients[i]);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (tcp_mode) {
        if (setup_tcp_listener(s, tcp_bind_ip, tcp_port) < 0)
            return 1;
    } else if (setup_listener(s, chat_path) < 0) {
        return 1;
    }
    setup_logger_socket(s, log_path);

    if (tcp_mode) {
        printf("chat_server: listening on TCP %s:%u (log: %s)\n",
               tcp_bind_ip, (unsigned)tcp_port, log_path);
        log_event("server started on TCP %s:%u, pid=%ld", tcp_bind_ip,
                  (unsigned)tcp_port, (long)getpid());
    } else {
        printf("chat_server: listening on %s (log: %s)\n", chat_path,
               log_path);
        log_event("server started on %s, pid=%ld", chat_path, (long)getpid());
    }
    fflush(stdout);

    while (!g_stop) {
        struct pollfd pfds[MAX_CLIENTS + 1];
        int slot_of[MAX_CLIENTS + 1];
        int nfds = 0;
        int ready;
        int k;

        pfds[nfds].fd = s->listen_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        slot_of[nfds] = -1;
        nfds++;

        for (i = 0; i < MAX_CLIENTS; i++) {
            if (s->clients[i].fd < 0)
                continue;
            pfds[nfds].fd = s->clients[i].fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            slot_of[nfds] = i;
            nfds++;
        }

        ready = poll(pfds, (nfds_t)nfds, POLL_TIMEOUT_MS);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "chat_server: poll: %s\n", strerror(errno));
            break;
        }
        if (ready == 0)
            continue;

        if (pfds[0].revents & POLLIN)
            accept_client(s);

        for (k = 1; k < nfds; k++) {
            int slot = slot_of[k];

            if (slot < 0 || s->clients[slot].fd < 0)
                continue;
            if (pfds[k].revents & POLLIN) {
                client_read(s, slot);
                continue;
            }
            if (pfds[k].revents & (POLLERR | POLLHUP | POLLNVAL))
                client_close(s, slot, "poll error/hangup");
        }
    }

    cleanup(s);
    return 0;
}
