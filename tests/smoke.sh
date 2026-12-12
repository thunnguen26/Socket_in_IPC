#!/usr/bin/env bash
#
# tests/smoke.sh - Kiem tra end-to-end cho chat nhom/tin rieng, logger, gui file,
# socketpair, fdpass va TCP loopback.
#
# Quy tac an toan:
#   - Khong sudo, khong cai package.
#   - Chi dung (kill) cac PID do chinh script nay khoi chay.
#   - Moi socket path nam trong thu muc tam cua lan chay, duoc xoa khi ket thuc.
#
# Chay: ./tests/smoke.sh   (sau khi da chay ./build.sh hoac de script tu build)

set -u

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN="$ROOT/bin"
WORK=$(mktemp -d /tmp/ipcchat-smoke.XXXXXX) || exit 1
CHAT_SOCK="$WORK/chat.sock"
LOG_SOCK="$WORK/log.sock"

PASS=0
FAIL=0
PIDS=""
STARTED_PIDS=""

cleanup() {
    # Chi dong cac fd FIFO va kill cac PID ma script nay da khoi chay.
    exec 5>&- 6>&- 7>&- 8>&- 2>/dev/null
    for pid in $PIDS; do
        if kill -0 "$pid" 2>/dev/null; then
            kill "$pid" 2>/dev/null || true
        fi
    done
    for pid in $PIDS; do
        wait "$pid" 2>/dev/null || true
    done
    rm -rf "$WORK"
}
trap cleanup EXIT INT TERM

pass() {
    PASS=$((PASS + 1))
    printf 'PASS: %s\n' "$1"
}

fail() {
    FAIL=$((FAIL + 1))
    printf 'FAIL: %s\n' "$1"
}

# wait_until <mô tả> <giây> <lệnh...>
wait_until() {
    local desc=$1
    local seconds=$2
    shift 2
    local i=0
    local limit=$((seconds * 10))

    while [ "$i" -lt "$limit" ]; do
        if "$@" >/dev/null 2>&1; then
            return 0
        fi
        sleep 0.1
        i=$((i + 1))
    done
    echo "  (het thoi gian cho: $desc)"
    return 1
}

LAST_PID=""
start_proc() {
    local out=$1
    shift
    "$@" >"$out" 2>&1 &
    LAST_PID=$!
    PIDS="$PIDS $LAST_PID"
}

wait_socket() {
    local path=$1
    wait_until "socket $path" 8 test -S "$path"
}

has_two_msg_usages() {
    [ "$(grep -Fc 'Usage: /msg <username> <content>' "$WORK/alice.out")" -ge 2 ]
}

# Mo FIFO o che do doc-ghi de khong bao gio block khi chua co reader.
open_fifo() {
    local fifo=$1
    local fd=$2

    mkfifo "$fifo" || return 1
    eval "exec $fd<>\"$fifo\""
}

echo "== Build =="
BUILD_LOG="$WORK/build.log"
if ( cd "$ROOT" && ./build.sh ) >"$BUILD_LOG" 2>&1; then
    pass "build.sh chay thanh cong"
else
    fail "build.sh that bai"
    cat "$BUILD_LOG"
    exit 1
fi

if grep -q "warning:" "$BUILD_LOG"; then
    fail "build co warning"
    grep "warning:" "$BUILD_LOG"
else
    pass "build khong co warning"
fi

for prog in chat_server chat_client log_server socketpair_demo fdpass_demo; do
    if [ -x "$BIN/$prog" ]; then
        pass "binary $prog ton tai"
    else
        fail "thieu binary $prog"
    fi
done

echo
echo "== Khoi dong logger va chat server =="
start_proc "$WORK/logger.out" "$BIN/log_server" "$LOG_SOCK"
LOGGER_PID=$LAST_PID
wait_socket "$LOG_SOCK" && pass "log_server tao socket datagram" || fail "log_server khong tao socket"

start_proc "$WORK/server.out" "$BIN/chat_server" "$CHAT_SOCK" "$LOG_SOCK"
SERVER_PID=$LAST_PID
wait_socket "$CHAT_SOCK" && pass "chat_server tao socket stream" || fail "chat_server khong tao socket"

if wait_until "log server started" 3 grep -q "listening on" "$WORK/logger.out"; then
    pass "log_server san sang"
else
    fail "log_server khong bao khoi dong"
fi

echo
echo "== Dang nhap ba client =="
open_fifo "$WORK/alice.fifo" 5 || fail "khong tao duoc fifo alice"
open_fifo "$WORK/bob.fifo" 6 || fail "khong tao duoc fifo bob"
open_fifo "$WORK/carol.fifo" 7 || fail "khong tao duoc fifo carol"

env -C "$WORK" "$BIN/chat_client" alice "$CHAT_SOCK" <"$WORK/alice.fifo" >"$WORK/alice.out" 2>&1 &
ALICE_PID=$!
PIDS="$PIDS $ALICE_PID"

env -C "$WORK" "$BIN/chat_client" bob "$CHAT_SOCK" <"$WORK/bob.fifo" >"$WORK/bob.out" 2>&1 &
BOB_PID=$!
PIDS="$PIDS $BOB_PID"

env -C "$WORK" "$BIN/chat_client" carol "$CHAT_SOCK" <"$WORK/carol.fifo" >"$WORK/carol.out" 2>&1 &
CAROL_PID=$!
PIDS="$PIDS $CAROL_PID"

if wait_until "alice login" 6 grep -q "Logged in as alice" "$WORK/alice.out"; then
    pass "alice dang nhap"
else
    fail "alice khong dang nhap duoc"
fi
if wait_until "bob login" 6 grep -q "Logged in as bob" "$WORK/bob.out"; then
    pass "bob dang nhap"
else
    fail "bob khong dang nhap duoc"
fi
if wait_until "carol login" 6 grep -q "Logged in as carol" "$WORK/carol.out"; then
    pass "carol dang nhap"
else
    fail "carol khong dang nhap duoc"
fi

# Ten trung: client thu ba dung ten alice phai bi tu choi.
timeout 5 "$BIN/chat_client" alice "$CHAT_SOCK" </dev/null >"$WORK/dup.out" 2>&1
if grep -q "Error: name is already in use" "$WORK/dup.out"; then
    pass "tu choi ten dang nhap trung"
else
    fail "khong tu choi ten trung"
    cat "$WORK/dup.out"
fi

echo
echo "== Chat nhom va LIST =="
printf 'hello from alice\n' >&5
if wait_until "bob nhan tin" 5 grep -q "alice: hello from alice" "$WORK/bob.out"; then
    pass "server phat tin nhan nhom toi bob"
else
    fail "bob khong nhan duoc tin nhan"
fi

printf '/list\n' >&6
if wait_until "list" 5 grep -Fq "Online: alice,bob,carol" "$WORK/bob.out"; then
    pass "LIST tra ve ca ba client"
else
    fail "LIST khong dung"
    tail -5 "$WORK/bob.out"
fi

echo
echo "== Tin nhan rieng =="
printf '/msg bob Hello Bob, private text with spaces | and a pipe\n' >&5
if wait_until "bob nhan DM" 5 grep -Fq \
    "*** Private message from alice: Hello Bob, private text with spaces | and a pipe" \
    "$WORK/bob.out"; then
    pass "tin rieng den dung bob va giu nguyen noi dung"
else
    fail "bob khong nhan duoc tin rieng"
    tail -10 "$WORK/bob.out"
fi
if wait_until "alice xac nhan DM" 5 grep -Fq \
    "*** Private message sent to bob." "$WORK/alice.out"; then
    pass "alice nhan xac nhan gui tin rieng"
else
    fail "alice khong nhan xac nhan tin rieng"
    tail -10 "$WORK/alice.out"
fi
sleep 0.2
printf '/list\n' >&7
if wait_until "carol van online" 5 grep -Fq \
    "Online: alice,bob,carol" "$WORK/carol.out"; then
    if grep -Fq "*** Private message from alice:" "$WORK/carol.out"; then
        fail "carol nhan duoc tin rieng khong danh cho minh"
    else
        pass "carol khong nhan tin rieng cua bob"
    fi
else
    fail "carol khong phan hoi sau tin rieng"
fi

printf '/msg\n' >&5
printf '/msg bob\n' >&5
if wait_until "cu phap thieu" 5 has_two_msg_usages; then
    pass "bao loi khi thieu nguoi nhan hoac noi dung"
else
    fail "khong bao loi cu phap /msg thieu"
fi
printf '/msg bad-name hello\n' >&5
if wait_until "ten nguoi nhan khong hop le" 5 grep -Fq \
    "Error: invalid receiver name" "$WORK/alice.out"; then
    pass "tu choi ten nguoi nhan khong hop le"
else
    fail "khong tu choi ten nguoi nhan khong hop le"
fi
printf '/msg nobody hello\n' >&5
if wait_until "nguoi nhan offline" 5 grep -Fq \
    "Error: receiver is not online" "$WORK/alice.out"; then
    pass "bao loi nguoi nhan offline"
else
    fail "khong bao loi nguoi nhan offline"
fi
printf '/msg alice hello\n' >&5
if wait_until "gui cho chinh minh" 5 grep -Fq \
    "Error: cannot send a private message to yourself" "$WORK/alice.out"; then
    pass "tu choi gui tin rieng cho chinh minh"
else
    fail "khong tu choi gui cho chinh minh"
fi

echo
echo "== Gui file nhi phan (mo rong) =="
head -c 65536 /dev/urandom >"$WORK/payload.bin"
printf '/send bob %s\n' "$WORK/payload.bin" >&5

if wait_until "bob nhan file" 15 test -f "$WORK/received/payload.bin"; then
    if cmp -s "$WORK/payload.bin" "$WORK/received/payload.bin"; then
        pass "file nhi phan 64 KiB duoc chuyen nguyen ven"
    else
        fail "noi dung file nhan khong khop"
    fi
else
    fail "bob khong nhan duoc file"
    tail -10 "$WORK/bob.out"
fi

if wait_until "alice xac nhan" 10 grep -q "File transfer complete" "$WORK/alice.out"; then
    pass "nguoi gui nhan xac nhan hoan tat"
else
    fail "nguoi gui khong nhan xac nhan hoan tat"
fi

# File vuot gioi han 5 MiB: client tu choi truoc khi gui.
truncate -s 6M "$WORK/big.bin"
printf '/send bob %s\n' "$WORK/big.bin" >&5
if wait_until "bao file qua lon" 5 grep -q "too large" "$WORK/alice.out"; then
    pass "tu choi file vuot 5 MiB"
else
    fail "khong tu choi file vuot 5 MiB"
fi

if kill -0 "$SERVER_PID" 2>/dev/null; then
    pass "chat_server van chay sau khi tu choi file lon"
else
    fail "chat_server da chet"
fi

echo
echo "== Kiem tra giao thuc va huy truyen giua chung (python3) =="
if command -v python3 >/dev/null 2>&1; then
    python3 - "$CHAT_SOCK" >"$WORK/proto.out" 2>&1 <<'PY'
import socket
import sys
import time

path = sys.argv[1]


def connect():
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(5)
    s.connect(path)
    return s


def recv_until(s, needle, buf=b""):
    while needle not in buf:
        data = s.recv(4096)
        if not data:
            raise SystemExit("unexpected EOF waiting for %r" % needle)
        buf += data
    return buf


# 1. Lenh khong hop le, ten file chua duong dan, dong qua dai.
s = connect()
s.sendall(b"LOGIN|mallory\n")
buf = recv_until(s, b"OK|LOGIN\n")
s.sendall(b"BOGUS\n")
buf = recv_until(s, b"ERR|unknown command\n")
print("unknown-command-ok")
s.sendall(b"DM|bob\n")
buf = recv_until(s, b"ERR|malformed DM command\n")
print("malformed-dm-rejected")
s.sendall(b"DM|bad-name|hello\n")
buf = recv_until(s, b"ERR|invalid receiver name\n")
print("invalid-dm-name-rejected")
s.sendall(b"DM|bob|\n")
buf = recv_until(s, b"ERR|missing message content\n")
print("empty-dm-rejected")
s.sendall(b"FILE|bob|../evil.bin|100\n")
buf = recv_until(s, b"ERR|invalid file name\n")
print("path-traversal-rejected")
s.sendall(b"A" * 2000)
buf = recv_until(s, b"ERR|line too long\n")
print("line-limit-ok")
s.close()

# 2. Bat dau truyen file roi ngat giua chung.
s = connect()
s.sendall(b"LOGIN|mallory2\n")
recv_until(s, b"OK|LOGIN\n")
s.sendall(b"FILE|bob|abort.bin|1000000\n")
recv_until(s, b"OK|FILE\n")
s.sendall(b"B" * 4096)
time.sleep(0.3)
s.close()
print("abort-sent")
PY
    if grep -q "unknown-command-ok" "$WORK/proto.out"; then
        pass "server tra ERR cho lenh khong hop le"
    else
        fail "server khong xu ly lenh khong hop le"
    fi
    if grep -q "malformed-dm-rejected" "$WORK/proto.out" &&
       grep -q "invalid-dm-name-rejected" "$WORK/proto.out" &&
       grep -q "empty-dm-rejected" "$WORK/proto.out"; then
        pass "server tu choi DM sai cu phap, ten sai va noi dung rong"
    else
        fail "server khong tu choi DM sai cu phap"
        cat "$WORK/proto.out"
    fi
    if grep -q "path-traversal-rejected" "$WORK/proto.out"; then
        pass "server tu choi ten file chua duong dan"
    else
        fail "server khong tu choi ten file ../evil.bin"
    fi
    if grep -q "line-limit-ok" "$WORK/proto.out"; then
        pass "server cat dong vuot 1024 byte"
    else
        fail "server khong cat dong qua dai"
        cat "$WORK/proto.out"
    fi
    if grep -q "abort-sent" "$WORK/proto.out"; then
        if wait_until "bob bi ngat khi truyen" 8 grep -q "connection closed during file transfer" "$WORK/bob.out"; then
            pass "huy truyen khi nguoi gui ngat (bob duoc thong bao qua dong ket noi)"
        else
            fail "bob khong nhan biet duoc huy truyen"
            tail -10 "$WORK/bob.out"
        fi
        if [ ! -e "$WORK/received/abort.bin" ]; then
            pass "khong de lai file do dang trong received/"
        else
            fail "con file do dang received/abort.bin"
        fi
    else
        fail "khong gui duoc kich ban huy truyen"
        cat "$WORK/proto.out"
    fi
    if [ ! -e "$WORK/evil.bin" ] && [ ! -e "$WORK/received/evil.bin" ]; then
        pass "khong ghi file ra ngoai received/"
    else
        fail "file bi ghi sai vi tri"
    fi
else
    echo "SKIP: khong co python3, bo qua kiem tra giao thuc nang cao"
fi

if kill -0 "$SERVER_PID" 2>/dev/null; then
    pass "chat_server van chay sau khi huy truyen"
else
    fail "chat_server da chet sau khi huy truyen"
fi

echo
echo "== Client moi sau su co, client ngat bat thuong =="
printf '/list\n' >&7
if wait_until "list carol" 5 grep -Fq "Online: alice,carol" "$WORK/carol.out"; then
    pass "LIST sau su co dung (bob da bi loai)"
else
    fail "LIST sau su co sai"
    tail -5 "$WORK/carol.out"
fi
printf '/quit\n' >&7
if wait_until "carol quit" 5 grep -q "Leaving chat" "$WORK/carol.out"; then
    pass "client thoat co trat tu bang /quit"
else
    fail "client khong thoat duoc bang /quit"
fi

kill -9 "$ALICE_PID" 2>/dev/null || true
if wait_until "server ghi nhan alice mat ket noi" 6 grep -q "alice disconnected" "$WORK/logger.out"; then
    pass "server xu ly client ngat bat thuong va ghi log"
else
    fail "server khong ghi nhan client ngat bat thuong"
    tail -10 "$WORK/logger.out"
fi
if kill -0 "$SERVER_PID" 2>/dev/null; then
    pass "chat_server van chay sau khi client bi kill -9"
else
    fail "chat_server chet khi client bi kill -9"
fi

# Xac nhan alice khong con trong danh sach.
open_fifo "$WORK/dave.fifo" 8 || fail "khong tao duoc fifo dave"
env -C "$WORK" "$BIN/chat_client" dave "$CHAT_SOCK" <"$WORK/dave.fifo" >"$WORK/dave.out" 2>&1 &
DAVE_PID=$!
PIDS="$PIDS $DAVE_PID"
wait_until "dave login" 6 grep -q "Logged in as dave" "$WORK/dave.out"
printf '/list\n' >&8
if wait_until "list dave" 5 grep -q "Online: dave" "$WORK/dave.out"; then
    pass "client bi kill -9 duoc loai khoi danh sach"
else
    fail "client bi kill -9 van con trong danh sach"
    tail -5 "$WORK/dave.out"
fi
printf '/quit\n' >&8

echo
echo "== Dung va khoi dong lai server/logger =="
kill "$SERVER_PID" 2>/dev/null || true
wait "$SERVER_PID" 2>/dev/null || true
if wait_until "socket bi xoa" 5 test ! -e "$CHAT_SOCK"; then
    pass "chat_server xoa socket path khi thoat"
else
    fail "socket path con lai sau khi thoat"
fi

# Khoi dong lai binh thuong.
start_proc "$WORK/server2.out" "$BIN/chat_server" "$CHAT_SOCK" "$LOG_SOCK"
SERVER_PID=$LAST_PID
if wait_socket "$CHAT_SOCK"; then
    pass "chat_server khoi dong lai duoc"
else
    fail "chat_server khong khoi dong lai duoc"
fi

# Kill -9 de lai socket path cu, lan chay sau phai unlink va bind lai.
kill -9 "$SERVER_PID" 2>/dev/null || true
wait "$SERVER_PID" 2>/dev/null || true
if [ -S "$CHAT_SOCK" ]; then
    pass "socket path cu con lai sau kill -9 (dung de test khoi dong lai)"
else
    fail "khong con socket path cu de test"
fi
start_proc "$WORK/server3.out" "$BIN/chat_server" "$CHAT_SOCK" "$LOG_SOCK"
SERVER_PID=$LAST_PID
if wait_socket "$CHAT_SOCK" && wait_until "server3 san sang" 3 grep -q "listening on" "$WORK/server3.out"; then
    pass "chat_server unlink socket path cu va khoi dong lai"
else
    fail "chat_server bi chan boi socket path cu"
    cat "$WORK/server3.out"
fi
kill "$SERVER_PID" 2>/dev/null || true
wait "$SERVER_PID" 2>/dev/null || true

kill "$LOGGER_PID" 2>/dev/null || true
wait "$LOGGER_PID" 2>/dev/null || true
if wait_until "log socket bi xoa" 5 test ! -e "$LOG_SOCK"; then
    pass "log_server xoa socket path khi thoat"
else
    fail "log socket con lai sau khi thoat"
fi

if grep -q "login:" "$WORK/logger.out" && grep -q "message from" "$WORK/logger.out"; then
    pass "logger nhan duoc log su kien qua SOCK_DGRAM"
else
    fail "logger khong nhan duoc log"
    head -20 "$WORK/logger.out"
fi

echo
echo "== socketpair_demo va fdpass_demo =="
if "$BIN/socketpair_demo" >"$WORK/sp.out" 2>&1; then
    if grep -q "parent" "$WORK/sp.out" && grep -q "child" "$WORK/sp.out" \
       && grep -q "received \"reply from child" "$WORK/sp.out"; then
        pass "socketpair_demo: cha-con trao doi hai chieu"
    else
        fail "socketpair_demo: thieu trao doi hai chieu"
        cat "$WORK/sp.out"
    fi
else
    fail "socketpair_demo tra ve loi"
    cat "$WORK/sp.out"
fi

if "$BIN/fdpass_demo" >"$WORK/fd.out" 2>&1; then
    if grep -q "SCM_RIGHTS" "$WORK/fd.out" && grep -q "content = \"fdpass demo" "$WORK/fd.out"; then
        pass "fdpass_demo: SCM_RIGHTS chuyen descriptor"
    else
        fail "fdpass_demo: khong doc duoc file qua descriptor"
        cat "$WORK/fd.out"
    fi
else
    fail "fdpass_demo tra ve loi"
    cat "$WORK/fd.out"
fi

echo
echo "== TCP transport loopback =="
if command -v python3 >/dev/null 2>&1; then
    if python3 "$ROOT/tests/tcp_smoke.py" "$BIN/chat_server" "$BIN/chat_client"; then
        pass "TCP loopback: chat nhom/tin rieng, LIST va chuyen file nhi phan"
    else
        fail "TCP loopback smoke test"
    fi
else
    echo "SKIP: khong co python3, bo qua TCP loopback smoke test"
fi

echo
echo "== Ket qua =="
echo "PASS=$PASS FAIL=$FAIL"
if [ "$FAIL" -ne 0 ]; then
    echo "Mot so kiem tra that bai. Xem log chi tiet o tren."
    exit 1
fi
echo "Tat ca kiem tra deu dat."
exit 0
