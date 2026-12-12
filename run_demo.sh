#!/bin/sh
# run_demo.sh - Chay demo tu dong cho cac phan cua de tai.
# Script nay chi chay chuong trinh da build; khong cai package, khong sudo,
# va chi dung cac PID do chinh no khoi chay.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BIN="$ROOT/bin"
WORK="$ROOT/demo-run"
CHAT_SOCK="/tmp/ipcchat.sock"
LOG_SOCK="/tmp/ipcchat-log.sock"

PIDS=""
CLIENT_PIDS=""

cleanup() {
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

if [ ! -x "$BIN/chat_server" ] || [ ! -x "$BIN/chat_client" ]; then
    echo "Chua co binary, dang chay build.sh ..."
    "$ROOT/build.sh"
fi

mkdir -p "$WORK"

wait_for_socket() {
    path=$1
    i=0
    while [ "$i" -lt 50 ]; do
        if [ -S "$path" ]; then
            return 0
        fi
        sleep 0.1
        i=$((i + 1))
    done
    echo "Timeout: khong thay socket $path" >&2
    return 1
}

echo "=== 1. Khoi dong log_server (Unix datagram) ==="
"$BIN/log_server" "$LOG_SOCK" >"$WORK/logger.out" 2>&1 &
PIDS="$PIDS $!"
wait_for_socket "$LOG_SOCK"

echo "=== 2. Khoi dong chat_server (Unix stream, poll) ==="
"$BIN/chat_server" "$CHAT_SOCK" "$LOG_SOCK" >"$WORK/server.out" 2>&1 &
PIDS="$PIDS $!"
wait_for_socket "$CHAT_SOCK"

echo "=== 3. Hai client chat ==="
(
    sleep 1
    printf 'Hello everyone, this is alice\n'
    sleep 1
    printf '/list\n'
    sleep 1
    printf '/msg bob Private hello to Bob\n'
    sleep 1
    printf '/quit\n'
) | "$BIN/chat_client" alice "$CHAT_SOCK" >"$WORK/alice.out" 2>&1 &
CLIENT_PIDS="$CLIENT_PIDS $!"

(
    sleep 2
    printf 'Hi alice, bob here\n'
    sleep 2
    printf '/quit\n'
) | "$BIN/chat_client" bob "$CHAT_SOCK" >"$WORK/bob.out" 2>&1 &
CLIENT_PIDS="$CLIENT_PIDS $!"
PIDS="$PIDS $CLIENT_PIDS"

# Cho hai client tu thoat (kich ban tren mat khoang 5 giay).
i=0
while [ "$i" -lt 100 ]; do
    alive=0
    for pid in $CLIENT_PIDS; do
        if kill -0 "$pid" 2>/dev/null; then
            alive=1
        fi
    done
    if [ "$alive" -eq 0 ]; then
        break
    fi
    sleep 0.1
    i=$((i + 1))
done

echo
echo "--- alice output ---"
cat "$WORK/alice.out" 2>/dev/null || true
echo "--- bob output ---"
cat "$WORK/bob.out" 2>/dev/null || true

echo
echo "=== 4. socketpair_demo (fork + socketpair) ==="
"$BIN/socketpair_demo"
echo
echo "=== 5. fdpass_demo (SCM_RIGHTS, phan mo rong) ==="
"$BIN/fdpass_demo"

echo
echo "=== 6. Log nhan duoc o log_server (SOCK_DGRAM) ==="
cat "$WORK/logger.out" 2>/dev/null || true

echo
echo "Demo xong. Dang dung server/logger ..."
