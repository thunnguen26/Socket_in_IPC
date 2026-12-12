/*
 * chat_protocol.hpp - Quy uoc giao thuc va ham tien ich dung chung.
 *
 * Moi lenh la mot dong ket thuc bang '\n'. Truong phan cach bang '|'.
 * Noi dung tin nhan la phan con lai sau truong lenh nen co the chua '|'.
 */
#ifndef CHAT_PROTOCOL_HPP
#define CHAT_PROTOCOL_HPP

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/* Duong dan mac dinh cua cac Unix domain socket (ngan, nam trong /tmp). */
#define CHAT_SOCKET_PATH "/tmp/ipcchat.sock"
#define LOG_SOCKET_PATH "/tmp/ipcchat-log.sock"

/* Mot dong giao thuc toi da 1024 byte, tinh ca ky tu '\n'. */
#define MAX_LINE 1024

/* Ten dang nhap: 1..15 ky tu chu, so hoac '_'. */
#define MAX_NAME_LEN 15

/* Gioi han so client dong thoi de dong LIST luon nam trong MAX_LINE. */
#define MAX_CLIENTS 32

/* Noi dung tin nhan toi da khi server phat lai "MSG|ten|noi_dung". */
#define MAX_MSG_CONTENT (MAX_LINE - (4 + MAX_NAME_LEN + 1 + 1))

/* Tin rieng: DM|ten|noi_dung, tinh ca newline trong gioi han dong. */
#define MAX_DM_CONTENT (MAX_LINE - (3 + MAX_NAME_LEN + 1 + 1))

/* Phan mo rong gui file: toi da 5 MiB, mot luot tai mot thoi diem. */
#define MAX_FILE_SIZE (5UL * 1024UL * 1024UL)
#define FILE_CHUNK 65536
#define MAX_FILENAME_LEN 255

/* Mot datagram log toi da 512 byte. */
#define MAX_LOG_RECORD 512

/*
 * Ghi du len byte len socket. Stream khong bao toan ranh gioi thong diep nen
 * write() co the ghi thieu; ham nay lap den khi het hoac loi.
 * MSG_NOSIGNAL: client dong ket noi khong lam tien trinh nhan SIGPIPE.
 * Tra ve so byte da ghi (== len) hoac -1 khi loi.
 */
static inline ssize_t ipc_write_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0;

    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return -1;
    }
    return (ssize_t)off;
}

/* Gui mot chuoi ket thuc bang '\0'; tra ve 0 khi thanh cong, -1 khi loi. */
static inline int ipc_send_str(int fd, const char *s)
{
    size_t len = strlen(s);

    if (ipc_write_all(fd, s, len) != (ssize_t)len)
        return -1;
    return 0;
}

/* Ten dang nhap hop le: 1..MAX_NAME_LEN ky tu [A-Za-z0-9_]. */
static inline int ipc_valid_name(const char *name)
{
    size_t i;
    size_t n;

    if (name == NULL)
        return 0;
    n = strlen(name);
    if (n < 1 || n > MAX_NAME_LEN)
        return 0;
    for (i = 0; i < n; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    return 1;
}

/*
 * Ten file nhan duoc phai la ten co so: khong rong, khong chua '/',
 * khong phai "." hoac "..". Nho vay khong the ghi ra ngoai received/.
 */
static inline int ipc_valid_basename(const char *name)
{
    size_t n;

    if (name == NULL)
        return 0;
    n = strlen(name);
    if (n < 1 || n > MAX_FILENAME_LEN)
        return 0;
    if (strchr(name, '/') != NULL)
        return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return 0;
    return 1;
}

/* Lay ten co so cua mot duong dan (phan sau '/' cuoi cung). */
static inline const char *ipc_basename(const char *path)
{
    const char *slash = strrchr(path, '/');

    return slash != NULL ? slash + 1 : path;
}

#endif /* CHAT_PROTOCOL_HPP */
