#!/usr/bin/env python3
"""Loopback integration test for the optional TCP chat transport."""

import os
import select
import socket
import subprocess
import sys
import tempfile
import time


def reserve_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def connect_retry(address, server, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if server.poll() is not None:
            raise RuntimeError("chat_server exited before accepting TCP clients")
        try:
            sock = socket.create_connection(address, timeout=0.5)
            sock.settimeout(5)
            return sock
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("timed out connecting to TCP chat_server")


def read_exact(stream, size):
    chunks = []
    remaining = size
    while remaining:
        chunk = stream.read(remaining)
        if not chunk:
            raise RuntimeError("unexpected EOF during TCP file transfer")
        chunks.append(chunk)
        remaining -= len(chunk)
    return b"".join(chunks)

def read_client_line(client, timeout=5):
    buffered = getattr(client, "_tcp_smoke_buffer", bytearray())
    deadline = time.monotonic() + timeout
    while b"\n" not in buffered:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RuntimeError("timed out waiting for chat_client output")
        ready, _, _ = select.select([client.stdout], [], [], remaining)
        if not ready:
            raise RuntimeError("timed out waiting for chat_client output")
        chunk = os.read(client.stdout.fileno(), 4096)
        if not chunk:
            raise RuntimeError("chat_client closed stdout unexpectedly")
        buffered.extend(chunk)
    line, _, rest = buffered.partition(b"\n")
    setattr(client, "_tcp_smoke_buffer", bytearray(rest))
    return line.decode(errors="replace")


def main():
    if len(sys.argv) != 3:
        raise SystemExit(
            "usage: tcp_smoke.py <chat_server_binary> <chat_client_binary>"
        )

    server_binary = os.path.abspath(sys.argv[1])
    client_binary = os.path.abspath(sys.argv[2])
    port = reserve_port()
    server = None
    clients = []
    chat_client = None

    with tempfile.TemporaryDirectory(prefix="ipcchat-tcp-smoke-") as work:
        log_path = os.path.join(work, "log.sock")
        server = subprocess.Popen(
            [server_binary, "--tcp", "127.0.0.1", str(port), log_path],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        try:
            address = ("127.0.0.1", port)
            alice = connect_retry(address, server)
            clients.append(alice)
            bob = connect_retry(address, server)
            clients.append(bob)
            carol = connect_retry(address, server)
            clients.append(carol)
            alice_stream = alice.makefile("rwb", buffering=0)
            bob_stream = bob.makefile("rwb", buffering=0)
            carol_stream = carol.makefile("rwb", buffering=0)

            alice_stream.write(b"LOGIN|alice\n")
            bob_stream.write(b"LOGIN|bob\n")
            carol_stream.write(b"LOGIN|carol\n")
            if alice_stream.readline() != b"OK|LOGIN\n":
                raise RuntimeError("TCP alice login failed")
            if bob_stream.readline() != b"OK|LOGIN\n":
                raise RuntimeError("TCP bob login failed")
            if carol_stream.readline() != b"OK|LOGIN\n":
                raise RuntimeError("TCP carol login failed")

            alice_stream.write(b"MSG|hello over TCP\n")
            if alice_stream.readline() != b"OK|MSG\n":
                raise RuntimeError("TCP message was not acknowledged")
            if bob_stream.readline() != b"MSG|alice|hello over TCP\n":
                raise RuntimeError("TCP group message was not relayed")
            if carol_stream.readline() != b"MSG|alice|hello over TCP\n":
                raise RuntimeError("TCP group message did not reach carol")

            bob_stream.write(b"LIST\n")
            if bob_stream.readline() != b"LIST|alice,bob,carol\n":
                raise RuntimeError("TCP LIST response was incorrect")

            payload = bytes(range(256)) * 300
            alice_stream.write(
                b"FILE|bob|binary.bin|" + str(len(payload)).encode() + b"\n"
            )
            if alice_stream.readline() != b"OK|FILE\n":
                raise RuntimeError("TCP file request was not accepted")
            expected_header = (
                b"FILE|alice|binary.bin|" + str(len(payload)).encode() + b"\n"
            )
            if bob_stream.readline() != expected_header:
                raise RuntimeError("TCP receiver did not get file metadata")
            alice_stream.write(payload)
            if read_exact(bob_stream, len(payload)) != payload:
                raise RuntimeError("TCP binary file contents did not match")
            if alice_stream.readline() != b"OK|FILE|DONE\n":
                raise RuntimeError("TCP sender did not receive completion")

            chat_client = subprocess.Popen(
                [
                    client_binary,
                    "--tcp",
                    "127.0.0.1",
                    str(port),
                    "charlie",
                ],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            if "Logged in as charlie." not in read_client_line(chat_client):
                raise RuntimeError("chat_client --tcp did not log in")
            if "Type a message," not in read_client_line(chat_client):
                raise RuntimeError("chat_client --tcp did not reach the prompt")
            chat_client.stdin.write("hello from TCP client\n")
            chat_client.stdin.flush()
            if bob_stream.readline() != b"MSG|charlie|hello from TCP client\n":
                raise RuntimeError("chat_client --tcp message was not relayed")
            if alice_stream.readline() != b"MSG|charlie|hello from TCP client\n":
                raise RuntimeError("TCP group message did not reach alice")
            if carol_stream.readline() != b"MSG|charlie|hello from TCP client\n":
                raise RuntimeError("TCP group message did not reach carol")

            private_text = "Private TCP text with spaces | and a pipe"
            chat_client.stdin.write("/msg bob " + private_text + "\n")
            chat_client.stdin.flush()
            if bob_stream.readline() != (
                "DM|charlie|" + private_text + "\n"
            ).encode():
                raise RuntimeError("TCP private message did not reach bob")
            if read_client_line(chat_client) != (
                "*** Private message sent to bob."
            ):
                raise RuntimeError("TCP sender did not see private confirmation")
            for other in (alice, carol):
                ready, _, _ = select.select([other], [], [], 0.2)
                if ready:
                    raise RuntimeError("TCP private message leaked to another client")

            chat_client.stdin.write("/msg\n")
            chat_client.stdin.flush()
            if read_client_line(chat_client) != (
                "Usage: /msg <username> <content>"
            ):
                raise RuntimeError("TCP malformed /msg syntax was not reported")
            chat_client.stdin.write("/msg nobody unavailable\n")
            chat_client.stdin.flush()
            if read_client_line(chat_client) != "Error: receiver is not online":
                raise RuntimeError("TCP offline receiver was not rejected")
            chat_client.stdin.write("/msg charlie self\n")
            chat_client.stdin.flush()
            if read_client_line(chat_client) != (
                "Error: cannot send a private message to yourself"
            ):
                raise RuntimeError("TCP self-message was not rejected")

            chat_client.stdin.write("/list\n")
            chat_client.stdin.flush()
            if read_client_line(chat_client) != "Online: alice,bob,carol,charlie":
                raise RuntimeError("chat_client --tcp LIST was incorrect")
            chat_client.stdin.write("/quit\n")
            chat_client.stdin.flush()
            if read_client_line(chat_client) != "*** Leaving chat.":
                raise RuntimeError("chat_client --tcp did not quit cleanly")
            if chat_client.wait(timeout=5) != 0:
                raise RuntimeError("chat_client --tcp exited with an error")

            print("PASS: TCP private/group chat, LIST and binary file relay")
        finally:
            if chat_client is not None and chat_client.poll() is None:
                chat_client.terminate()
                try:
                    chat_client.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    chat_client.kill()
                    chat_client.wait(timeout=3)
            for sock in clients:
                try:
                    sock.close()
                except OSError:
                    pass
            if server is not None:
                server.terminate()
                try:
                    server.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait(timeout=3)
            if server is not None and server.returncode not in (0, -15):
                stderr = server.stderr.read().decode(errors="replace")
                raise RuntimeError(
                    "TCP chat_server failed with status %d: %s"
                    % (server.returncode, stderr)
                )


if __name__ == "__main__":
    main()
