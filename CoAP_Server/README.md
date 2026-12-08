# CoAP Sensor Server

Asynchronous CoAP server in C++. Publish readings with `POST /sensor`, and clients read the latest value with
`GET /sensor`. The resource is also observable (RFC 7641), so clients can
subscribe and receive an automatic notification after each successful
publication. This is the base for the group-communication phase and for the
comparison against MQTT.

## Features

- Event-driven CoAP UDP server (RFC 7252) built on libcoap 4.3.5b.
- Accepts CON and NON requests.
- Piggybacked responses (default) or separate/asynchronous responses
  (CON request → empty ACK → separate CON response after a configurable
  delay).
- `POST /sensor` validates and stores the latest reading (payload and
  Content-Format).
- `GET /sensor` returns 2.05 Content with Content-Format and Max-Age, or
  4.04 Not Found while no reading exists.
- Observe support: `GET /sensor` with `Observe: 0` subscribes the client;
  every successful POST notifies all observers with the new value, a
  monotonically increasing Observe sequence number, the stored Content-Format
  and Max-Age.
- Observe cancellation with `Observe: 1` or a RST.
- Configurable payload limit: 4.00 Bad Request for an empty payload and 4.13
  Request Entity Too Large above the limit.
- Human-readable stdout logs and optional per-message CSV logs
  (`rx`, `tx`, `ack`, `notify`).
- Every relevant parameter is a startup option.

## Requirements

- Linux (tested environment), CMake ≥ 3.20, a C++20 compiler and Ninja (or
  another CMake generator).
- Python 3 for the smoke test.
- Internet access on first configure to download libcoap, or a system-wide
  libcoap 3 installation.

## Build

```sh
cmake -S CoAP_Server -B CoAP_Server/build -G Ninja \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build CoAP_Server/build -j
```

On the first configure, libcoap `v4.3.5b` is downloaded and built with only the
required features (UDP server, async responses; no DTLS/OSCORE/TCP). To use an
installed libcoap 3 instead:

```sh
cmake -S CoAP_Server -B CoAP_Server/build -G Ninja \
      -DCOAP_SERVER_FETCH_LIBCOAP=OFF
```

## Run

```sh
./CoAP_Server/build/coap_server \
  --bind 0.0.0.0 --port 5683 --resource /sensor
```

With the default `--bind 0.0.0.0`, nodes on the local network can reach the
server at `coap://<server-ip>:5683/sensor`.

## Startup options

| Option | Default | Description |
| --- | --- | --- |
| `-b`, `--bind ADDRESS` | `0.0.0.0` | Local address to bind. |
| `-p`, `--port PORT` | `5683` | Server UDP port. |
| `-r`, `--resource PATH` | `/sensor` | CoAP resource path. |
| `-m`, `--response-mode MODE` | `piggyback` | `piggyback` or `separate` (asynchronous responses). |
| `--separate-delay-ms MS` | `10` | Delay before a separate response (1–60000 ms). |
| `-t`, `--notify-type TYPE` | `non` | Observe notification type: `con` or `non`. |
| `--ack-timeout-ms MS` | `2000` | Initial ACK timeout for CON messages (1000–3600000 ms; libcoap requires at least one second). |
| `--ack-random-factor F` | `1.5` | ACK timeout randomization factor (1.0–10.0). |
| `--max-retransmit N` | `4` | Maximum number of CON retransmissions (1–20). |
| `--max-payload BYTES` | `1024` | Maximum accepted POST payload (1–1024). |
| `--max-age SECONDS` | `60` | Max-Age option on GET responses and notifications. |
| `--default-content-format N` | `0` | Content-Format used when the POST does not carry one (0 = text/plain). |
| `--log-level LEVEL` | `info` | `debug`, `info`, `warn`, `error` or `off`. |
| `--log-csv PATH` | disabled | Append per-message records to a CSV file. |
| `--no-log-payload` | — | Omit payload previews from logs. |
| `--log-payload-bytes N` | `64` | Maximum number of bytes in a payload preview (up to 4096). |
| `-h`, `--help` | — | Show help. |
| `-v`, `--version` | — | Show version information. |

## CoAP behavior

### `POST /sensor`

- Requires a non-empty payload; otherwise it returns 4.00 Bad Request.
- Stores the payload and the received Content-Format (or the value of
  `--default-content-format`).
- Returns 2.04 Changed on success.
- Returns 4.13 Request Entity Too Large if the payload exceeds
  `--max-payload`.
- A rejected POST does not replace the latest valid reading.
- On success, it triggers an Observe notification for every subscribed
  client.

### `GET /sensor`

- Returns 2.05 Content with the stored payload, Content-Format and Max-Age.
- Returns 4.04 Not Found while no reading exists.
- The payload is copied when the request is handled; a separate response
  returns the value that existed when the request arrived.

### Observe (RFC 7641)

The resource is advertised as observable (`obs`) in `/.well-known/core`.
Register an observer with a GET that carries `Observe: 0`:

```text
GET /sensor  Observe: 0  →  2.05 Content  Observe: <seq>  <latest value>
```

The initial response returns the current reading (or 4.04 if there is none, in
which case the subscription is not created). After that, each successful
`POST /sensor` notifies every observer:

```text
POST /sensor (new value)
  → observer 1: 2.05 Content  Observe: <seq+1>  <new value>
  → observer 2: 2.05 Content  Observe: <seq+1>  <new value>
```

Properties:

- Notifications carry the observer's original token and the stored
  Content-Format and Max-Age.
- The Observe option is a 24-bit sequence number. It increases on every
  notification so clients can detect reordered or missing notifications.
- With `--notify-type non` (default), notifications are NON. After five
  consecutive NON notifications, libcoap sends one CON notification to check
  that the observer is still alive (RFC 7641 §4.5). With
  `--notify-type con`, every notification is CON and is retransmitted using
  `--ack-timeout-ms`, `--ack-random-factor` and `--max-retransmit` until the
  client acknowledges it.
- Cancel a subscription with `GET /sensor` carrying `Observe: 1`, or by
  replying to a CON notification with a RST.
- In `--response-mode separate`, Observe still works. The registration GET
  receives an empty ACK and then a separate CON 2.05 with the Observe option.
  Notifications themselves are never deferred: they are server-initiated
  messages, so they are handled immediately (as CON or NON as configured).
- Notifications are state-based: if several POSTs are handled before the event
  loop sends the notification, libcoap coalesces them and observers receive
  the latest reading. The Observe sequence still advances.

### CON, NON and separate responses

- Both request types are accepted.
- In `piggyback` mode, a CON request receives an ACK carrying the response and
  a NON request receives a NON response.
- In `separate` mode, a CON request first receives an empty ACK and, after
  `--separate-delay-ms`, a separate CON response that the client must
  acknowledge. A NON request still receives an immediate NON response.
- Separate mode uses libcoap's `coap_register_async`; the event loop is never
  blocked while waiting for the delay.

## Logs

stdout contains one line per event with a UTC timestamp, level, event, peer,
type, code, URI, MID, token, byte count and, optionally, a payload preview.

With `--log-csv`, a file is created (or appended) with the columns:

```text
timestamp_utc,timestamp_unix_ms,event,peer,type,code,uri,mid,token,
payload_bytes,content_format,payload_preview
```

`event` is one of:

- `rx` — request received from a node;
- `tx` — direct response sent to a request;
- `ack` — empty ACK sent in separate mode;
- `notify` — server-initiated Observe notification (no request arrives on the
  wire for it).

`content_format` is empty when the message has no Content-Format option.

## Tests

```sh
ctest --test-dir CoAP_Server/build --output-on-failure
```

The smoke test (`tests/smoke_test.py`) uses raw UDP sockets and its own CoAP
encoder/decoder to verify, independently of libcoap:

- GET before a reading exists → 4.04;
- empty POST → 4.00;
- valid CON/NON POSTs → 2.04 and Content-Format preservation;
- CON/NON GET → 2.05, payload and Max-Age;
- unknown resource → 4.04;
- payload above the limit → 4.13 without losing the previous reading;
- separate mode: empty ACK, CON response with the correct token, immediate
  NON response;
- transmission parameters: CON retransmission after the ACK timeout;
- clean shutdown with a separate response still pending;
- Observe: failed subscription, registration, NON notifications with
  increasing sequence numbers, cancellation and no notification after
  cancellation;
- `/.well-known/core` discovery marking the resource as observable;
- Observe with CON notifications and acknowledgement;
- Observe combined with separate responses (registration and notification);
- a notification delivered while a separate response with the same token is
  still pending;
- CSV file contents, including `notify` records.

## Structure

```text
CoAP_Server/
├── CMakeLists.txt
├── include/coap_server/
│   ├── config.hpp        # options and command-line parsing
│   ├── logger.hpp        # stdout/CSV logging
│   ├── sensor_store.hpp  # in-memory latest reading
│   └── server.hpp        # server and handlers
├── src/
│   ├── config.cpp
│   ├── logger.cpp
│   ├── main.cpp
│   ├── sensor_store.cpp
│   └── server.cpp
└── tests/smoke_test.py
```

`main` validates the configuration, creates the `Logger`, `SensorStore` and
`Server`, and enters the `coap_io_process` loop. The server registers the
resource and its GET/POST handlers; every request is handled without blocking
the event loop. POST handlers call `coap_resource_notify_observers` after a
successful store update, and libcoap delivers the Observe notifications during
the same event loop.

## Limitations and next steps

- No DTLS/OSCORE, TCP or WebSockets in this version.
- In-memory state only; readings are not persisted across runs.
- A single resource (`--resource`); apart from libcoap's automatic
  `/.well-known/core` discovery there is no resource discovery.
- Each reading is limited to 1024 bytes (the maximum value of
  `--max-payload`); libcoap blockwise mode is enabled, but the application
  enforces the limit.
- Single-threaded event loop; this is intentional for the comparison and keeps
  the timing measurements simple.
- Next phase: run the ESP32/ESP8266 publishers, measure latency and overhead
  for CoAP Observe versus MQTT, and document the group-communication
  comparison.
