#!/bin/sh
# build.sh - Bien dich cac chuong trinh C++ cua de tai IPC sockets.
# Khong cai dat package, khong can quyen root.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CXX=${CXX:-g++}
CXXFLAGS=${CXXFLAGS:-"-std=c++17 -Wall -Wextra -O2"}
OUT="$ROOT/bin"

if ! command -v "$CXX" >/dev/null 2>&1; then
    echo "build.sh: khong tim thay trinh bien dich '$CXX'." >&2
    echo "Tren Ubuntu: sudo apt install build-essential" >&2
    exit 1
fi

mkdir -p "$OUT"

build_program() {
    src=$1
    name=$2
    echo "  CXX src/$src -> bin/$name"
    # shellcheck disable=SC2086
    "$CXX" $CXXFLAGS -o "$OUT/$name" "$ROOT/src/$src"
}

echo "Building with: $CXX $CXXFLAGS"
build_program chat_server.cpp chat_server
build_program chat_client.cpp chat_client
build_program log_server.cpp log_server
build_program socketpair_demo.cpp socketpair_demo
build_program fdpass_demo.cpp fdpass_demo

echo "Build OK. Binaries in $OUT/"
