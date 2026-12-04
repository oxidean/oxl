---
covers:
  - runtime/rt.c
  - runtime/rt.h
  - runtime/rt-node.mjs
  - std/net/net.oxl
  - tests/net_unix_test.oxl
  - tests/net_udp_test.oxl
  - tests/run.sh
---

# net transport: AF_UNIX sockets + bounded UDP datagram API

Two transport additions to `std/net` + `runtime/rt.c`:

- Issue #236: unix-domain stream sockets behind the existing
  `Conn`/`Listener` surface shape.
- Issue #219 prerequisite: bounded UDP datagram API per the approved
  architecture/security spike
  (`.ox-agent/work/archived/WI-0023-*/artifacts/quic-architecture-spike.md`,
  "Datagram transport prerequisite").

## AF_UNIX sockets (#236)

`Conn` is reused unchanged — a unix stream socket is a plain fd, so a
unix `Conn` satisfies `io.Reader/Writer/Closer` and composes with
`tls.client(c)`/`http` the same way a TCP `Conn` does. The listener is a
distinct type because `Listener.port()` has no unix analogue.

```oxl
fn dial_unix(path: str) -> [Conn, err]
fn dial_unix_timeout(path: str, tmo_ms: int) -> [Conn, err]

struct UnixListener { fd: int, st: shared, g: int, path: str }
fn listen_unix(path: str) -> [UnixListener, err]
fn (l mut UnixListener) accept() -> [Conn, err]
fn (l mut UnixListener) close() -> err   // closes + removes the socket file
fn (l ref UnixListener) rawfd() -> int   // escape hatch (accept deadline via set_rcvtimo*)
```

Bound choices:

- `listen_unix` removes a stale socket file before bind (a restart over
  a live-traffic socket otherwise fails EADDRINUSE), and `close`
  removes the bound path after closing — Go's `ListenUnix` contract.
- Path length is bounded by the platform `sun_path` field (108 bytes
  Linux/Windows, 104 macOS); longer paths fail with an error.
- Filesystem paths only — Linux abstract-namespace sockets (NUL-led
  `sun_path`) are not exposed; `path` is an oxl `str` with no interior
  NUL contract.
- Windows: AF_UNIX exists since Windows 10 17063 via ws2_32
  `sockaddr_un`. rt.c includes `<afunix.h>` when the toolchain ships it
  and otherwise spells the ABI itself (`AF_UNIX=1`, `{u16; char[108]}` —
  identical layout to POSIX). `bind` unlinks via `DeleteFile` first and
  `close` removes the file, matching POSIX caller semantics. The Git
  Bash leg gates the unix-socket *test* on `uname` if the environment
  cannot exercise it; the code compiles on all three CI OSes.

## UDP datagram API (#219 prerequisite)

Single `UDPConn` type covering addressed and connected operation (Go's
`UDPConn` shape) — one close latch, one fd, `conn` flag records
connectedness.

```oxl
struct UDPAddr { ip: int, port: int }   // ip is packed h32 (parse_ipv4 order)
fn udp_addr(host: str, port: int) -> [UDPAddr, err]   // parse/resolve once
fn (a ref UDPAddr) str() -> str                        // "a.b.c.d:port"
fn ipstr(ip: int) -> str                               // h32 -> "a.b.c.d"

struct UDPConn { fd: int, st: shared, g: int, conn: int }
fn listen_udp(port: int) -> [UDPConn, err]    // bound INADDR_ANY:port; 0 = ephemeral
fn dial_udp(host: str, port: int) -> [UDPConn, err]  // connected (default peer)
fn (c mut UDPConn) sendto(b: []byte, a: UDPAddr) -> [int, err]
struct Dgram { n: int, from: UDPAddr }             // recvfrom's [T, err] payload
fn (c mut UDPConn) recvfrom(b: []byte) -> [Dgram, err]
fn (c mut UDPConn) read(b: []byte) -> [int, err]    // connected only
fn (c mut UDPConn) write(b: []byte) -> [int, err]   // connected only
fn (c ref UDPConn) local_addr() -> UDPAddr
fn (c ref UDPConn) remote_addr() -> UDPAddr         // connected only; 0.0.0.0:0 else
fn (c mut UDPConn) set_recv_deadline_ms(ms: int) -> err  // SO_RCVTIMEO; 0 clears
fn (c mut UDPConn) close() -> err
fn (c ref UDPConn) rawfd() -> int
fn is_timeout(e: err) -> bool
let max_datagram = 65535                  // largest UDP payload; truncation-proof buffer
```

### Documented semantics (per the spike's requirements)

- **IPv4-only first release — deliberate.** The resolver and every
  sockaddr shim in rt.c are `sockaddr_in`/`AF_INET` today; dual-stack
  (`sockaddr_in6`, Happy Eyeballs) is deferred to the QUIC transport
  work that will actually need it. `UDPAddr` hides the wire form, so a
  later `ip6` field/extension does not break the ABI-level shape.
- **Readiness/deadlines, no busy loop.** Receive waits are kernel
  blocking calls bounded by `SO_RCVTIMEO` (`set_recv_deadline_ms`);
  callers run them on the blocking pool (`spawnBlocking`), the same
  contract `net.Conn.read` already uses. Expiry surfaces as the
  interned `"net: udp: timed out"` err — `net.is_timeout(e)`
  classifies it (portable errno spellings stay inside rt.c via
  `rt_sock_err_class`).
- **Truncation is an error, never silent.** POSIX `recvmsg` sets
  `msg_flags & MSG_TRUNC` for over-buffer datagrams; Winsock surfaces
  `WSAEMSGSIZE`. Both
  map to `"net: udp: recvfrom: datagram larger than buffer"`. The
  datagram's prefix still lands in `b` (`d.n = len(b)`) and the peer
  address is best-effort valid, but the caller must treat the datagram
  as lost and size buffers for the expected bound (`max_datagram` =
  65535 covers every legal UDP payload). Connected-mode `read` routes
  through `recvfrom` kernel-side so truncation is loud there too
  (POSIX `read()` on a datagram socket would clip silently).
- **Unreachable peers.** `sendto` is fire-and-forget — ICMP
  port-unreachable does not fail the send. On a *connected* socket a
  pending ICMP error surfaces as `ECONNREFUSED` on the next
  `read`/`write` (POSIX; Winsock `WSAECONNRESET`/`WSAEPORTUNREACH`) —
  an ordinary `err`, no special type.
- **Interrupts.** `EINTR` from send/recv is retried inside the shim —
  oxl code never sees it.
- **Buffer ownership.** `sendto`/`write` never retain `b`; `recvfrom`/
  `read` fill caller-owned `b`. No hidden copies.
- **Connected vs addressed.** `read`/`write` require `conn == 1`
  (else `"net: udp: not connected"`); `sendto` on a connected conn is
  rejected with `"net: udp: sendto on connected conn"` (POSIX would
  return `EISCONN`; making it explicit keeps the contract identical on
  Winsock). `recvfrom` works in both modes; on a connected conn the
  kernel already filters to the peer.
- **JS lane.** rt-node.mjs gains honest `trap21` stubs for the new
  `rt_sock_*` natives — no silent UDP-over-TCP emulation (spike
  requirement).

### Runtime shims (all under `#ifdef OXL_NET`, `-errno` convention)

```c
int64_t rt_sock_unix_bind(int64_t fd, OxlStr path);     // unlink+file bind
int64_t rt_sock_unix_connect(int64_t fd, OxlStr path, int64_t tmo_ms);
int64_t rt_sock_sendto(int64_t fd, RtSlice b, int64_t ip_h32, int64_t port);
int64_t rt_sock_recvfrom(int64_t fd, RtSlice b, RtSlice addr_out); // addr_out[0..6): ip4||port BE
int64_t rt_sock_udp_connect(int64_t fd, int64_t ip_h32, int64_t port);
int64_t rt_sock_name(int64_t fd, RtSlice addr_out);     // getsockname
int64_t rt_sock_peer(int64_t fd, RtSlice addr_out);     // getpeername
int64_t rt_sock_err_class(int64_t code);                // 1 timeout, 2 truncated, 0 other
```

All names share the `rt_sock_` prefix so the driver's existing
`needs_net` emitted-text scan (cmd/oxl/main.oxl) turns on `OXL_NET`
(and `-lws2_32` on Windows) with no driver changes — the bootstrap
snapshot is untouched.
