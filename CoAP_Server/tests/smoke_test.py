#!/usr/bin/env python3
"""Raw-socket smoke test for the CoAP sensor server.

The test intentionally uses a tiny CoAP encoder/decoder instead of libcoap's
client so that the server's wire behaviour (CON/NON, separate responses) is
verified independently.
"""

from __future__ import annotations

import argparse
import os
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time

COAP_TYPE_CON = 0
COAP_TYPE_NON = 1
COAP_TYPE_ACK = 2
COAP_TYPE_RST = 3

COAP_CODE_POST = 2
COAP_CODE_GET = 1

OPT_OBSERVE = 6
OPT_URI_PATH = 11
OPT_CONTENT_FORMAT = 12
OPT_MAX_AGE = 14


def encode_uint(value: int) -> bytes:
    if value == 0:
        return b""
    length = (value.bit_length() + 7) // 8
    return value.to_bytes(length, "big")


def decode_uint(value: bytes) -> int:
    return int.from_bytes(value, "big") if value else 0


def encode_option(delta: int, value: bytes) -> bytes:
    def split(number: int) -> tuple[int, bytes]:
        if number < 13:
            return number, b""
        if number < 269:
            return 13, bytes([number - 13])
        if number < 65805:
            return 14, struct.pack("!H", number - 269)
        raise ValueError("option delta/length too large")

    delta_nibble, delta_extra = split(delta)
    length_nibble, length_extra = split(len(value))
    return (
        bytes([(delta_nibble << 4) | length_nibble])
        + delta_extra
        + length_extra
        + value
    )


def build_message(
    msg_type: int,
    code: int,
    mid: int,
    token: bytes = b"",
    options: list[tuple[int, bytes]] | None = None,
    payload: bytes = b"",
) -> bytes:
    header = bytes(
        [0x40 | (msg_type << 4) | len(token), code, (mid >> 8) & 0xFF, mid & 0xFF]
    )
    message = bytearray(header)
    message.extend(token)

    last_number = 0
    for number, value in sorted(options or []):
        message.extend(encode_option(number - last_number, value))
        last_number = number

    if payload:
        message.append(0xFF)
        message.extend(payload)
    return bytes(message)


def parse_message(data: bytes) -> dict:
    if len(data) < 4:
        raise ValueError(f"short CoAP message: {data!r}")

    first = data[0]
    version = (first >> 6) & 0x03
    msg_type = (first >> 4) & 0x03
    token_length = first & 0x0F
    code = data[1]
    mid = struct.unpack("!H", data[2:4])[0]

    if version != 1:
        raise ValueError(f"unexpected CoAP version {version}")

    position = 4
    token = data[position : position + token_length]
    position += token_length

    options: list[tuple[int, bytes]] = []
    payload = b""
    number = 0
    while position < len(data):
        if data[position] == 0xFF:
            payload = data[position + 1 :]
            position = len(data)
            break

        header = data[position]
        position += 1
        delta = header >> 4
        length = header & 0x0F

        if delta == 13:
            delta = 13 + data[position]
            position += 1
        elif delta == 14:
            delta = 269 + struct.unpack("!H", data[position : position + 2])[0]
            position += 2
        elif delta == 15:
            raise ValueError("invalid option delta 15")

        if length == 13:
            length = 13 + data[position]
            position += 1
        elif length == 14:
            length = 269 + struct.unpack("!H", data[position : position + 2])[0]
            position += 2
        elif length == 15:
            raise ValueError("invalid option length 15")

        number += delta
        value = data[position : position + length]
        position += length
        options.append((number, value))

    return {
        "type": msg_type,
        "code": code,
        "mid": mid,
        "token": token,
        "options": options,
        "payload": payload,
    }


def option_value(message: dict, number: int) -> bytes | None:
    for option_number, value in message["options"]:
        if option_number == number:
            return value
    return None


def free_udp_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


class ServerProcess:
    def __init__(self, binary: str, extra_args: list[str], csv_path: str):
        self.port = free_udp_port()
        self.command = [
            binary,
            "--bind",
            "127.0.0.1",
            "--port",
            str(self.port),
            "--log-csv",
            csv_path,
            *extra_args,
        ]
        self.process = subprocess.Popen(
            self.command,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        self.output = ""
        self._wait_until_ready()

    def _wait_until_ready(self) -> None:
        deadline = time.time() + 5.0
        assert self.process.stdout is not None
        stream = self.process.stdout
        while time.time() < deadline:
            if self.process.poll() is not None:
                self.output += stream.read()
                raise RuntimeError(
                    f"server exited during startup:\n{self.output}\n"
                    f"command: {' '.join(self.command)}"
                )

            readable, _, _ = select.select([stream], [], [], 0.1)
            if not readable:
                continue

            chunk = os.read(stream.fileno(), 4096)
            if not chunk:
                continue
            self.output += chunk.decode("utf-8", errors="replace")
            if "ready (GET returns" in self.output:
                return

        raise RuntimeError(
            f"server did not become ready within 5 seconds:\n{self.output}\n"
            f"command: {' '.join(self.command)}"
        )

    def stop(self) -> None:
        if self.process.poll() is None:
            self.process.terminate()
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait(timeout=5)
        if self.process.stdout is not None:
            self.output += self.process.stdout.read()

    def assert_clean_exit(self) -> None:
        if self.process.returncode != 0:
            raise RuntimeError(
                f"server exited with {self.process.returncode}:\n{self.output}"
            )


def receive(sock: socket.socket, timeout: float = 3.0) -> dict:
    sock.settimeout(timeout)
    data, _ = sock.recvfrom(4096)
    return parse_message(data)


def send_request(sock: socket.socket, server: ServerProcess, message: bytes) -> dict:
    sock.sendto(message, ("127.0.0.1", server.port))
    return receive(sock)


def receive_and_ack(sock: socket.socket, server: ServerProcess,
                    timeout: float = 3.0) -> dict:
    message = receive(sock, timeout)
    if message["type"] == COAP_TYPE_CON:
        sock.sendto(
            build_message(COAP_TYPE_ACK, 0, message["mid"]),
            ("127.0.0.1", server.port),
        )
    return message


def receive_two_and_ack(
    sock: socket.socket,
    server: ServerProcess,
    first_matches,
    second_matches,
    timeout: float = 3.0,
) -> tuple[dict, dict]:
    """Receive two messages in any order, ACKing each CON immediately."""
    first = None
    second = None
    deadline = time.time() + timeout
    while first is None or second is None:
        remaining = deadline - time.time()
        if remaining <= 0:
            raise AssertionError("timed out waiting for two messages")
        message = receive_and_ack(sock, server, remaining)
        matched = False
        if first is None and first_matches(message):
            first = message
            matched = True
        if second is None and second_matches(message):
            second = message
            matched = True
        if not matched:
            raise AssertionError(f"unexpected message: {message}")
    return first, second


def expect_no_message(sock: socket.socket, timeout: float = 0.6) -> None:
    sock.settimeout(timeout)
    try:
        data, _ = sock.recvfrom(4096)
    except socket.timeout:
        return
    raise AssertionError(f"unexpected message: {parse_message(data)}")


def check(condition: bool, description: str) -> None:
    if not condition:
        raise AssertionError(description)
    print(f"  ok: {description}")


def request_options(path: str, content_format: int | None = None) -> list[tuple[int, bytes]]:
    options: list[tuple[int, bytes]] = []
    for segment in path.strip("/").split("/"):
        options.append((OPT_URI_PATH, segment.encode("ascii")))
    if content_format is not None:
        options.append((OPT_CONTENT_FORMAT, encode_uint(content_format)))
    return options


def run_standard_case(binary: str, csv_path: str) -> None:
    print("standard/piggyback mode")
    server = ServerProcess(
        binary, ["--max-payload", "8", "--max-age", "7"], csv_path
    )
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            mid = 1000

            print(" CON GET before any POST")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid,
                    b"\x01",
                    request_options("/sensor"),
                ),
            )
            check(response["type"] == COAP_TYPE_ACK, "GET before POST is acknowledged")
            check(response["code"] == 132, "GET without a reading returns 4.04")

            print(" empty CON POST")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 1,
                    b"\x02",
                    request_options("/sensor"),
                ),
            )
            check(response["type"] == COAP_TYPE_ACK, "empty POST is acknowledged")
            check(response["code"] == 128, "empty POST returns 4.00 Bad Request")

            print(" NON GET after empty POST")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_NON,
                    COAP_CODE_GET,
                    mid + 2,
                    b"\x03",
                    request_options("/sensor"),
                ),
            )
            check(response["type"] == COAP_TYPE_NON, "NON GET gets a NON response")
            check(response["code"] == 132, "empty POST does not create a reading")

            print(" GET unknown resource")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 3,
                    b"\x04",
                    request_options("/unknown"),
                ),
            )
            check(response["type"] == COAP_TYPE_ACK, "unknown resource is acknowledged")
            check(response["code"] == 132, "unknown resource returns 4.04")

            print(" CON POST")
            token = b"\x05\x06"
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 4,
                    token,
                    request_options("/sensor", 0),
                    b"first",
                ),
            )
            check(response["type"] == COAP_TYPE_ACK, "CON POST is acknowledged")
            check(response["code"] == 68, "CON POST returns 2.04 Changed")
            check(response["token"] == token, "response echoes the token")
            check(response["mid"] == mid + 4, "piggybacked ACK echoes the MID")

            print(" NON POST")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_NON,
                    COAP_CODE_POST,
                    mid + 5,
                    b"\x07",
                    request_options("/sensor", 50),
                    b"second",
                ),
            )
            check(response["type"] == COAP_TYPE_NON, "NON POST gets a NON response")
            check(response["code"] == 68, "NON POST returns 2.04 Changed")

            print(" CON GET")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 6,
                    b"\x08",
                    request_options("/sensor"),
                ),
            )
            check(response["type"] == COAP_TYPE_ACK, "CON GET is acknowledged")
            check(response["code"] == 69, "CON GET returns 2.05 Content")
            check(response["payload"] == b"second", "GET returns the latest value")
            check(
                option_value(response, OPT_CONTENT_FORMAT) == encode_uint(50),
                "GET preserves the POSTed content format",
            )
            check(
                option_value(response, OPT_MAX_AGE) == encode_uint(7),
                "GET carries the configured Max-Age",
            )

            print(" NON GET")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_NON,
                    COAP_CODE_GET,
                    mid + 7,
                    b"\x09",
                    request_options("/sensor"),
                ),
            )
            check(response["type"] == COAP_TYPE_NON, "NON GET gets a NON response")
            check(response["code"] == 69, "NON GET returns 2.05 Content")
            check(response["payload"] == b"second", "NON GET returns the latest value")

            print(" oversized POST")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 8,
                    b"\x0a",
                    request_options("/sensor"),
                    b"123456789",
                ),
            )
            check(response["type"] == COAP_TYPE_ACK, "rejected POST is acknowledged")
            check(response["code"] == 141, "oversized POST returns 4.13")

            print(" GET after a rejected POST")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_NON,
                    COAP_CODE_GET,
                    mid + 9,
                    b"\x0b",
                    request_options("/sensor"),
                ),
            )
            check(response["code"] == 69, "latest valid reading is still available")
            check(response["payload"] == b"second", "rejected POST kept the old value")
    finally:
        server.stop()
    server.assert_clean_exit()


def run_separate_case(binary: str, csv_path: str) -> None:
    print("separate/asynchronous response mode")
    server = ServerProcess(
        binary,
        [
            "--response-mode",
            "separate",
            "--separate-delay-ms",
            "10",
            "--default-content-format",
            "50",
        ],
        csv_path,
    )
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            mid = 2000

            print(" CON GET before any POST")
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid,
                    b"\xaa",
                    request_options("/sensor"),
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK, "GET before POST gets an empty ACK")
            check(ack["code"] == 0, "GET empty ACK has code 0.00")
            check(ack["mid"] == mid, "GET empty ACK echoes the request MID")
            response = receive(client)
            check(response["type"] == COAP_TYPE_CON, "error response is still CON")
            check(response["code"] == 132, "separate GET without a reading is 4.04")
            client.sendto(
                build_message(COAP_TYPE_ACK, 0, response["mid"]),
                ("127.0.0.1", server.port),
            )

            print(" CON POST")
            token = b"\xbb\xcc"
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 1,
                    token,
                    request_options("/sensor"),
                    b"async",
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK, "separate mode sends an empty ACK")
            check(ack["code"] == 0, "empty ACK has code 0.00")
            check(ack["mid"] == mid + 1, "empty ACK echoes the request MID")
            check(ack["token"] == b"", "empty ACK has no token")

            response = receive(client)
            check(response["type"] == COAP_TYPE_CON, "separate response is CON")
            check(response["code"] == 68, "separate response is 2.04 Changed")
            check(response["token"] == token, "separate response echoes the token")

            # Acknowledge the separate CON response.
            client.sendto(
                build_message(
                    COAP_TYPE_ACK,
                    0,
                    response["mid"],
                ),
                ("127.0.0.1", server.port),
            )

            print(" CON GET")
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 2,
                    b"\xdd",
                    request_options("/sensor"),
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "GET empty ACK")
            response = receive(client)
            check(response["type"] == COAP_TYPE_CON, "GET separate response is CON")
            check(response["code"] == 69, "GET separate response is 2.05")
            check(response["payload"] == b"async", "separate GET returns the value")
            check(
                option_value(response, OPT_CONTENT_FORMAT) == encode_uint(50),
                "separate GET uses the default content format",
            )
            client.sendto(
                build_message(COAP_TYPE_ACK, 0, response["mid"]),
                ("127.0.0.1", server.port),
            )

            print(" NON GET")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_NON,
                    COAP_CODE_GET,
                    mid + 3,
                    b"\xee",
                    request_options("/sensor"),
                ),
            )
            check(response["type"] == COAP_TYPE_NON, "NON GET stays NON in separate mode")
            check(response["code"] == 69, "NON GET returns 2.05")
            check(response["payload"] == b"async", "NON GET returns the value")

            print(" NON POST")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_NON,
                    COAP_CODE_POST,
                    mid + 4,
                    b"\xff",
                    request_options("/sensor"),
                    b"non",
                ),
            )
            check(response["type"] == COAP_TYPE_NON, "NON POST stays NON in separate mode")
            check(response["code"] == 68, "NON POST returns 2.04")

            print(" CON GET after NON POST")
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 5,
                    b"\x11",
                    request_options("/sensor"),
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "final GET empty ACK")
            response = receive(client)
            check(response["code"] == 69, "final GET returns 2.05")
            check(response["payload"] == b"non", "NON POST updated the reading")
            client.sendto(
                build_message(COAP_TYPE_ACK, 0, response["mid"]),
                ("127.0.0.1", server.port),
            )
    finally:
        server.stop()
    server.assert_clean_exit()


def run_retransmit_case(binary: str, csv_path: str) -> None:
    print("separate response retransmission parameters")
    server = ServerProcess(
        binary,
        [
            "--response-mode",
            "separate",
            "--separate-delay-ms",
            "10",
            "--ack-timeout-ms",
            "1000",
            "--ack-random-factor",
            "1.0",
            "--max-retransmit",
            "1",
        ],
        csv_path,
    )
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            mid = 3000
            token = b"\x33\x44"
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid,
                    token,
                    request_options("/sensor"),
                    b"retry",
                ),
                ("127.0.0.1", server.port),
            )

            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "empty ACK")

            first = receive(client)
            check(first["type"] == COAP_TYPE_CON, "separate response is CON")
            check(first["code"] == 68, "separate response is 2.04")

            # Deliberately do not ACK the separate response. With a 1 s ACK
            # timeout and one retransmission, libcoap must resend it.
            retransmission = receive(client, timeout=2.5)
            check(retransmission["type"] == COAP_TYPE_CON, "retransmission is CON")
            check(retransmission["mid"] == first["mid"], "retransmission reuses MID")
            check(retransmission["code"] == 68, "retransmission keeps 2.04")
            check(retransmission["token"] == token, "retransmission reuses token")

            client.sendto(
                build_message(COAP_TYPE_ACK, 0, retransmission["mid"]),
                ("127.0.0.1", server.port),
            )
    finally:
        server.stop()
    server.assert_clean_exit()


def run_pending_async_shutdown_case(binary: str, csv_path: str) -> None:
    print("shutdown with a pending separate response")
    server = ServerProcess(
        binary,
        ["--response-mode", "separate", "--separate-delay-ms", "5000"],
        csv_path,
    )
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    4000,
                    b"\x55",
                    request_options("/sensor"),
                    b"pending",
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(
                ack["type"] == COAP_TYPE_ACK and ack["code"] == 0,
                "request acknowledged before shutdown",
            )
            # Stop while the separate response is still pending.
    finally:
        server.stop()
    server.assert_clean_exit()


def run_observe_case(binary: str, csv_path: str) -> None:
    print("Observe: subscribe, notify and cancel")
    server = ServerProcess(
        binary, ["--notify-type", "non", "--max-age", "7"], csv_path
    )
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            mid = 5000

            print(" Observe GET before any reading")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid,
                    b"\x61",
                    request_options("/sensor") + [(OPT_OBSERVE, b"")],
                ),
            )
            check(response["type"] == COAP_TYPE_ACK, "observe GET is acknowledged")
            check(response["code"] == 132, "observe GET without a reading is 4.04")
            check(
                option_value(response, OPT_OBSERVE) is None,
                "failed observe GET carries no Observe option",
            )

            print(" create the first reading")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 1,
                    b"\x62",
                    request_options("/sensor"),
                    b"first",
                ),
            )
            check(response["code"] == 68, "first reading stored")

            print(" register with Observe:0")
            token = b"\x63\x64"
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 2,
                    token,
                    request_options("/sensor") + [(OPT_OBSERVE, b"")],
                ),
            )
            check(response["type"] == COAP_TYPE_ACK, "subscription is acknowledged")
            check(response["code"] == 69, "subscription returns 2.05")
            check(response["payload"] == b"first", "subscription returns current value")
            observe_value = option_value(response, OPT_OBSERVE)
            check(observe_value is not None, "subscription response has Observe option")
            check(
                option_value(response, OPT_MAX_AGE) == encode_uint(7),
                "subscription response carries Max-Age",
            )
            previous_observe = decode_uint(observe_value)

            print(" update the reading (NON notification)")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 3,
                    b"\x65",
                    request_options("/sensor"),
                    b"second",
                ),
            )
            check(response["code"] == 68, "second reading stored")
            notification = receive(client)
            check(
                notification["type"] == COAP_TYPE_NON,
                "default notification type is NON",
            )
            check(notification["code"] == 69, "notification is 2.05 Content")
            check(notification["token"] == token, "notification echoes the token")
            check(notification["payload"] == b"second", "notification carries the update")
            notification_observe = option_value(notification, OPT_OBSERVE)
            check(notification_observe is not None, "notification has Observe option")
            first_observe = decode_uint(notification_observe)
            check(
                first_observe > previous_observe,
                "Observe sequence increases",
            )

            print(" second update")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 4,
                    b"\x66",
                    request_options("/sensor"),
                    b"third",
                ),
            )
            check(response["code"] == 68, "third reading stored")
            notification = receive(client)
            check(notification["payload"] == b"third", "second notification is delivered")
            second_observe = decode_uint(
                option_value(notification, OPT_OBSERVE) or b""
            )
            check(
                second_observe > first_observe,
                "Observe sequence keeps increasing",
            )

            print(" cancel with Observe:1")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 5,
                    token,
                    request_options("/sensor") + [(OPT_OBSERVE, encode_uint(1))],
                ),
            )
            check(response["code"] == 69, "cancel returns the current value")
            check(response["payload"] == b"third", "cancel returns the latest value")
            check(
                option_value(response, OPT_OBSERVE) is None,
                "cancel response has no Observe option",
            )

            print(" update after cancellation")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 6,
                    b"\x67",
                    request_options("/sensor"),
                    b"fourth",
                ),
            )
            check(response["code"] == 68, "reading after cancel is stored")
            expect_no_message(client)
            check(True, "cancelled observer receives no notification")

            print(" resource discovery advertises Observe")
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 7,
                    b"\x68",
                    request_options("/.well-known/core"),
                ),
            )
            check(response["code"] == 69, "discovery returns 2.05")
            check(b"</sensor>" in response["payload"], "discovery lists /sensor")
            check(b"obs" in response["payload"], "discovery marks the resource observable")
    finally:
        server.stop()
    server.assert_clean_exit()


def run_observe_con_case(binary: str, csv_path: str) -> None:
    print("Observe with CON notifications")
    server = ServerProcess(
        binary,
        [
            "--notify-type",
            "con",
            "--ack-timeout-ms",
            "1000",
            "--ack-random-factor",
            "1.0",
        ],
        csv_path,
    )
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            mid = 6000
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid,
                    b"\x71",
                    request_options("/sensor"),
                    b"one",
                ),
            )
            check(response["code"] == 68, "reading stored before subscription")

            token = b"\x72\x73"
            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 1,
                    token,
                    request_options("/sensor") + [(OPT_OBSERVE, b"")],
                ),
            )
            check(response["code"] == 69, "CON subscription returns 2.05")
            previous_observe = decode_uint(option_value(response, OPT_OBSERVE) or b"")

            response = send_request(
                client,
                server,
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 2,
                    b"\x74",
                    request_options("/sensor"),
                    b"two",
                ),
            )
            check(response["code"] == 68, "update stored")
            notification = receive_and_ack(client, server)
            check(notification["type"] == COAP_TYPE_CON, "notification is CON")
            check(notification["code"] == 69, "CON notification is 2.05")
            check(notification["token"] == token, "CON notification token")
            check(notification["payload"] == b"two", "CON notification payload")
            check(
                decode_uint(option_value(notification, OPT_OBSERVE) or b"")
                > previous_observe,
                "CON notification Observe sequence increases",
            )
    finally:
        server.stop()
    server.assert_clean_exit()


def run_observe_separate_case(binary: str, csv_path: str) -> None:
    print("Observe combined with separate responses")
    server = ServerProcess(
        binary,
        [
            "--response-mode",
            "separate",
            "--separate-delay-ms",
            "20",
            "--notify-type",
            "con",
            "--ack-timeout-ms",
            "1000",
            "--ack-random-factor",
            "1.0",
        ],
        csv_path,
    )
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            mid = 7000

            print(" create a reading in separate mode")
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid,
                    b"\x81",
                    request_options("/sensor"),
                    b"async",
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "empty ACK")
            response = receive_and_ack(client, server)
            check(response["code"] == 68, "separate POST response is 2.04")

            print(" subscribe in separate mode")
            token = b"\x82\x83"
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 1,
                    token,
                    request_options("/sensor") + [(OPT_OBSERVE, b"")],
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "empty ACK")
            response = receive_and_ack(client, server)
            check(response["type"] == COAP_TYPE_CON, "subscription response is CON")
            check(response["code"] == 69, "subscription response is 2.05")
            check(response["payload"] == b"async", "subscription returns the value")
            observe_value = option_value(response, OPT_OBSERVE)
            check(observe_value is not None, "separate subscription has Observe option")
            previous_observe = decode_uint(observe_value)

            print(" POST triggers both a separate response and a notification")
            post_token = b"\x84"
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 2,
                    post_token,
                    request_options("/sensor"),
                    b"update",
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "empty ACK")

            notification, response = receive_two_and_ack(
                client,
                server,
                lambda message: message["code"] == 69
                and message["token"] == token,
                lambda message: message["code"] == 68
                and message["token"] == post_token,
            )
            check(notification["type"] == COAP_TYPE_CON, "notification is CON")
            check(notification["payload"] == b"update", "notification carries the update")
            check(
                decode_uint(option_value(notification, OPT_OBSERVE) or b"")
                > previous_observe,
                "notification sequence increases in separate mode",
            )
            check(response["type"] == COAP_TYPE_CON, "POST response is still separate CON")
            check(response["code"] == 68, "POST response is 2.04")
    finally:
        server.stop()
    server.assert_clean_exit()


def run_observe_during_defer_case(binary: str, csv_path: str) -> None:
    print("Observe notification while a separate response is pending")
    server = ServerProcess(
        binary,
        [
            "--response-mode",
            "separate",
            "--separate-delay-ms",
            "300",
            "--notify-type",
            "non",
        ],
        csv_path,
    )
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            mid = 8000

            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid,
                    b"\x91",
                    request_options("/sensor"),
                    b"first",
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "empty ACK")
            response = receive_and_ack(client, server)
            check(response["code"] == 68, "initial reading stored")

            # Register and post again before the 300 ms separate response is
            # due. The notification uses the registration token, so it must
            # not be mistaken for the pending deferred response.
            registration_token = b"\x92\x93"
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_GET,
                    mid + 1,
                    registration_token,
                    request_options("/sensor") + [(OPT_OBSERVE, b"")],
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "empty ACK")

            post_token = b"\x94"
            client.sendto(
                build_message(
                    COAP_TYPE_CON,
                    COAP_CODE_POST,
                    mid + 2,
                    post_token,
                    request_options("/sensor"),
                    b"second",
                ),
                ("127.0.0.1", server.port),
            )
            ack = receive(client)
            check(ack["type"] == COAP_TYPE_ACK and ack["code"] == 0, "empty ACK")

            notification = receive(client)
            check(notification["type"] == COAP_TYPE_NON, "notification is immediate")
            check(notification["code"] == 69, "notification is 2.05")
            check(
                notification["token"] == registration_token,
                "notification uses the registration token",
            )
            check(
                notification["payload"] == b"second",
                "notification carries the new reading",
            )
            check(
                option_value(notification, OPT_OBSERVE) is not None,
                "notification has Observe option",
            )

            registration, post_response = receive_two_and_ack(
                client,
                server,
                lambda message: message["code"] == 69
                and message["token"] == registration_token,
                lambda message: message["code"] == 68
                and message["token"] == post_token,
            )
            check(
                registration["type"] == COAP_TYPE_CON,
                "deferred registration response is CON",
            )
            check(
                registration["payload"] == b"first",
                "deferred registration keeps its snapshot",
            )
            check(
                option_value(registration, OPT_OBSERVE) is not None,
                "deferred registration has Observe option",
            )
            check(
                post_response["type"] == COAP_TYPE_CON,
                "deferred POST response is CON",
            )
    finally:
        server.stop()
    server.assert_clean_exit()


def check_csv(path: str, expect_empty_ack: bool,
              expect_notify: bool = False) -> None:
    print("CSV log")
    with open(path, "r", encoding="utf-8") as log:
        lines = [line for line in log.read().splitlines() if line]
    check(len(lines) > 1, "CSV contains a header and message records")
    check(lines[0].startswith("timestamp_utc,timestamp_unix_ms,event"), "CSV header")
    check(any(',"rx",' in line for line in lines[1:]), "CSV has rx records")
    check(any(',"tx",' in line for line in lines[1:]), "CSV has tx records")
    if expect_empty_ack:
        check(
            any(',"ack",' in line for line in lines[1:]),
            "CSV has empty ACK records",
        )
    if expect_notify:
        check(
            any(',"notify",' in line for line in lines[1:]),
            "CSV has Observe notification records",
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", help="path to the coap_server executable")
    args = parser.parse_args()

    binary = os.path.abspath(args.binary)
    if not os.path.isfile(binary):
        print(f"server binary not found: {binary}", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="coap-server-test-") as directory:
        standard_csv = os.path.join(directory, "standard.csv")
        separate_csv = os.path.join(directory, "separate.csv")
        retransmit_csv = os.path.join(directory, "retransmit.csv")
        pending_csv = os.path.join(directory, "pending.csv")
        observe_csv = os.path.join(directory, "observe.csv")
        observe_con_csv = os.path.join(directory, "observe-con.csv")
        observe_separate_csv = os.path.join(directory, "observe-separate.csv")
        observe_pending_csv = os.path.join(directory, "observe-pending.csv")
        try:
            run_standard_case(binary, standard_csv)
            run_separate_case(binary, separate_csv)
            run_retransmit_case(binary, retransmit_csv)
            run_pending_async_shutdown_case(binary, pending_csv)
            run_observe_case(binary, observe_csv)
            run_observe_con_case(binary, observe_con_csv)
            run_observe_separate_case(binary, observe_separate_csv)
            run_observe_during_defer_case(binary, observe_pending_csv)
            check_csv(standard_csv, expect_empty_ack=False)
            check_csv(separate_csv, expect_empty_ack=True)
            check_csv(retransmit_csv, expect_empty_ack=True)
            check_csv(observe_csv, expect_empty_ack=False, expect_notify=True)
            check_csv(observe_con_csv, expect_empty_ack=False, expect_notify=True)
            check_csv(observe_separate_csv, expect_empty_ack=True, expect_notify=True)
            check_csv(observe_pending_csv, expect_empty_ack=True, expect_notify=True)
        except Exception as error:  # noqa: BLE001 - test harness
            print(f"\nFAILED: {error}", file=sys.stderr)
            return 1

    print("\nall smoke tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
