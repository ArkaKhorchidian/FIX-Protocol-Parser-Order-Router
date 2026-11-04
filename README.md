# FIX Protocol Parser & Order Router

A production-quality C++20 implementation of a FIX 4.2 stream parser, session
state machine, and order router. Built to show protocol-layer engineering, not
just strategy-layer work.

---

## What is FIX?

FIX (Financial Information eXchange) is the dominant messaging protocol for
electronic trading. Every order that crosses a major exchange — equities,
futures, options — is almost certainly wrapped in a FIX message at some point
in its lifecycle. Market makers, prime brokers, buy-side OMS/EMS systems, and
electronic trading infrastructure teams all speak FIX every day.

The protocol is deceptively simple on paper (tag=value pairs separated by SOH)
and surprisingly subtle in practice: sequence number management, gap recovery,
heartbeat supervision, and checksum framing are the parts that separate a
working implementation from a demo.

---

## Implementation Scope

**FIX 4.2 subset implemented:**

| MsgType | Name                  | Status |
|---------|-----------------------|--------|
| A       | Logon                 | ✓      |
| 5       | Logout                | ✓      |
| 0       | Heartbeat             | ✓      |
| 1       | TestRequest           | ✓      |
| 2       | ResendRequest         | ✓      |
| 4       | SequenceReset         | ✓      |
| D       | NewOrderSingle        | ✓      |
| F       | OrderCancelRequest    | ✓      |
| 8       | ExecutionReport       | ✓      |
| 9       | OrderCancelReject     | ✓      |
| G       | OrderCancelReplaceRequest | stretch |

Not implemented: encrypted sessions (EncryptMethod != 0), FIX 4.4+ fields,
multi-leg instruments.

---

## Architecture

```
TCP socket bytes
       │
       ▼
 ┌─────────────┐
 │  FIXParser  │  Phase 1: framing + BodyLength/CheckSum validation
 │             │  Phase 2: tag-value extraction → FIXMessage
 └──────┬──────┘
        │ FIXMessage
        ▼
 ┌─────────────────┐
 │   FIXSession    │  Sequence number management, heartbeat/gap recovery
 │  state machine  │  Logon → Active → Logout state transitions
 └──────┬──────────┘
        │ application messages
        ▼
 ┌─────────────────┐
 │   OrderRouter   │  symbol → venue routing, ClOrdID generation
 │                 │  pending order state tracking
 └──────┬──────────┘
        │
   ┌────┴────┐
   │  Venue  │  POSIX TCP socket + FIXSession per venue
   └─────────┘
```

For the full connectivity-to-matching picture, the order router connects to the
[lock-free SPSC](https://github.com/ArkaKhorchidian/Lock-Free-Queue-SPSC-Ring-Buffer) queue as the inbound message queue
between the TCP receive thread and the parser thread, and the routed orders feed
into the [limit order book simulator](https://github.com/ArkaKhorchidian/Limit-Order-Book-Simulator) matching engine.

---

## FIX Message Format

Every FIX message is a sequence of `tag=value` pairs separated by SOH (ASCII 0x01):

```
8=FIX.4.2 | 9=126 | 35=D | 49=BROKER | 56=VENUE | 34=2 | 52=20240101-09:30:00.000 |
11=ORDER001 | 55=AAPL | 54=1 | 60=20240101-09:30:00.000 | 38=100 | 40=2 | 44=150.00 |
10=034 |
```
*(pipe shown in place of SOH for readability)*

Key fields:
- **Tag 8** `BeginString` — protocol version: `FIX.4.2`
- **Tag 9** `BodyLength` — byte count from tag 35 through the SOH before tag 10
- **Tag 35** `MsgType` — message type (`D`=NewOrderSingle, `8`=ExecutionReport, …)
- **Tag 10** `CheckSum` — sum of all preceding bytes mod 256, zero-padded to 3 digits

BodyLength and CheckSum are validated **before** tag-value parsing. Parsing a
message with an invalid checksum is a security and correctness risk.

---

## Session State Machine

```
DISCONNECTED
    │  connect()
    ▼
CONNECTING
    │  TCP established
    ▼
LOGON_SENT ──── no Logon within timeout ──► DISCONNECTED
    │  Logon (A) received
    ▼
  ACTIVE ◄──────────────────────────────────────────┐
    │                                                │
    ├── No send for HeartBtInt s → send Heartbeat   │
    ├── No recv for HeartBtInt+tol s → TestRequest  │
    ├── No TestRequest response → disconnect ────────┘ (reconnect)
    ├── Gap (seq too high) → ResendRequest
    ├── Seq too low, no PossResend → Logout + disconnect
    └── Logout received → respond + disconnect
    │
LOGOUT_SENT
    │  Logout received or timeout
    ▼
DISCONNECTED
```

### Sequence number gap handling (FIX 4.2 §4.3)

| Condition              | Action                                    |
|------------------------|-------------------------------------------|
| seq == expected        | Accept, increment expected                |
| seq > expected         | Send `ResendRequest(BeginSeq=expected, EndSeq=0)` |
| seq < expected, PossResend=Y | Accept (duplicate/retransmit)       |
| seq < expected, no PossResend | Logout + disconnect (protocol violation) |

---

## Usage

### Build

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build . --parallel
```

Dependencies: `libspdlog-dev`, `cmake >= 3.20`, C++20 compiler (GCC 12+ or Clang 16+).
GoogleTest is auto-fetched via FetchContent if not found as a system package.

**macOS / Apple Clang note:** On macOS, pass `-DCMAKE_PREFIX_PATH=/opt/homebrew` (or wherever
Homebrew installs packages) so CMake can locate spdlog:
```bash
cmake .. -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_PREFIX_PATH=/opt/homebrew
```

When running tests on macOS, set `ASAN_OPTIONS=detect_container_overflow=0` to suppress a known
false positive in Google Test's JSON printer that triggers under ASan:
```bash
ASAN_OPTIONS=detect_container_overflow=0 ctest --output-on-failure
```

### Run tests

```bash
cd build
ctest --output-on-failure
```

Tests run with `-fsanitize=address,undefined`.

### Decode a FIX session file

```bash
./fix_replay data/sample_session.txt
```

Output:
```
[Logon     ]  SeqNum=1  Sender=BROKER  Target=VENUE  HeartBtInt=30
[Logon     ]  SeqNum=1  Sender=VENUE   Target=BROKER  HeartBtInt=30
[NewOrderSi]  SeqNum=2  Sender=BROKER  Target=VENUE  ClOrdID=BROKER_00000001  Symbol=AAPL  Side=BUY  Qty=100  OrdType=LMT  Price=150.00
[Execution ]  SeqNum=2  Sender=VENUE   Target=BROKER  ClOrdID=BROKER_00000001  ExecType=NEW  Symbol=AAPL  CumQty=0  LeavesQty=100  AvgPx=0
...
```

### Generate a synthetic session

```bash
./fix_gen --orders 20 --output /tmp/session.txt
./fix_replay /tmp/session.txt
```

---

## Design Decisions

**Two-phase parsing.** BodyLength and CheckSum are validated in a first pass
over the raw bytes, before any tag-value extraction. This means a message with
a corrupted checksum never reaches the tag parser — important for correctness
and security.

**Flat tag storage.** `FIXMessage` uses a 32-slot flat array (`hot_tags_`) for
the first 32 tags, with an `unordered_map` overflow. A linear scan over 32
`{int, string_view}` pairs is typically faster than a hash lookup for the dense
field sets of typical FIX messages (< 30 tags).

**No exceptions on the parse path.** The parser returns `std::expected<FIXMessage,
ParseError>` — never throws. Protocol parsers in trading systems must be
exception-safe and latency-predictable. `std::expected` is C++23; Apple Clang
doesn't ship it yet, so a thin polyfill lives in `include/util/expected.hpp`
with an identical API. Swap it out for `<expected>` once your toolchain catches up.

**Pre-reserved message buffer.** `FIXMessage::build_field` stores `string_view`s
into `raw_`, which is a `std::string`. A string that reallocates silently
invalidates all stored views — a subtle, zero-symptom memory bug. The fix:
`make_outbound()` pre-reserves 4 KiB (well above any real FIX message) so the
backing storage never moves during field construction.

**POSIX sockets, no Boost.** The `Venue` class connects directly via
`getaddrinfo` + `connect` + `recv`. This shows comfort working at the socket
level and keeps the dependency footprint minimal.

**O2, not O3.** Correctness over raw throughput for a protocol parser. O3
optimisations (auto-vectorisation, aggressive inlining) can mask bugs on rare
code paths; O2 is the standard choice for infrastructure libraries at most shops.

---

## References

1. FIX Protocol Specification 4.2: https://www.fixtrading.org/standards/fix-4-2/
2. FIX Protocol Limited resources: https://www.fixtrading.org/
3. Stevens, W.R. — *Unix Network Programming, Vol. 1* (POSIX sockets reference)
4. LMAX Disruptor (high-performance order routing architecture context):
   https://lmax-exchange.github.io/disruptor/
