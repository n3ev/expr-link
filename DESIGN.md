# expr-link: design document

Two microcontroller boards exchange messages over a serial link. Board A sends an arithmetic expression; board B evaluates it and returns the result.

```
Board A input:  -sqrt(2+4.25*8)
Board B output: -6.0
```

This document covers what was built, the decisions behind it (including the alternatives that were rejected), how it was validated, and what is still unproven. The chronological record of iterations, including the bugs found along the way, is in [`docs/LOG.md`](docs/LOG.md). A complete console session from the simulated boards is in [`docs/sim-session.txt`](docs/sim-session.txt).

---

## Summary

| | |
|---|---|
| Boards | 2 × ATmega2560 (Arduino Mega 2560), bare-metal C, avr-libc, no Arduino core |
| Link | UART1 ↔ UART1, 38400 baud 8N1, 3 wires (TX, RX, GND) |
| Framing | COBS, `0x00` delimiters, CRC-16/CCITT-FALSE, **explicit length byte** |
| Reliability | Stop-and-wait ARQ: 250 ms timeout, 4 attempts; responder de-duplicates retransmissions |
| Evaluator | Shunting-yard, no recursion, no heap, fixed 40-entry stacks, 120-character limit |
| Operators | `+ - * / ^ ( )`, unary `-`/`+`, `sqrt abs sin cos tan ln log exp`, `pi e` |
| Numbers | IEEE-754 binary32 (the only floating type avr-gcc has); results sent as raw float bits |
| Footprint | A: 9.7 KB flash, 2.0 KB static RAM, 346 B peak stack. B: 14.9 KB flash, 2.2 KB RAM, 544 B peak stack |
| Validation | Unit and property tests, differential fuzzing, Python oracle, exhaustive CRC analysis, 1M-request lossy-link soak, and the **actual firmware binaries running on two simulated ATmega2560s** |

The things the tests found that matter most (details in §7.3):

1. **A one-bit error could produce a wrong answer that passed the CRC.** If the trailing `0x00` delimiter flips to `0x01`, COBS decodes the packet plus one extra zero byte. For a CRC with no final XOR, that extended frame *always* passes. The soak test produced 4 wrong answers in 4,000 requests on its two harshest links before the explicit length byte was added, and 0 in 1,000,000 after.
2. **`2^10` printed `1023.999` on the target**, although every host test passed. avr-libc computes `pow` as `exp(y·ln x)` in single precision. This was only caught because the real binary runs in a simulator.

---

## 1. Requirements

From the brief:

- **R1:** Two MCU boards exchange messages; A sends an expression, B evaluates it and returns the result.
- **R2:** Support `+ - * /`, `sqrt()` and round brackets. Extensions are welcome.
- **R3:** The emphasis is on process: alternatives considered, problems hit, validation.

Derived, because this is a proof of concept for spacecraft subsystems:

- **R4: The link is imperfect.** Bytes can be corrupted, lost or cut off. A wrong answer is worse than no answer: every request must end in either the correct result or an explicit error.
- **R5: Resources are bounded and known.** No dynamic allocation and no unbounded recursion. Worst-case memory is fixed at compile time and measured (NASA/JPL "Power of Ten" rules 1–3, MISRA C:2012 rule 17.2).
- **R6: A fault in one board must not hang the other**, and a hung board must recover by itself.
- **R7: It must be verifiable without hardware**, since none was provided, and the verification should exercise the real firmware rather than a re-implementation of it.

Non-goals: security (an internal spacecraft bus between trusted boards), throughput (one request at a time is plenty), and arbitrary precision.

---

## 2. Architecture

```mermaid
flowchart LR
  subgraph A["Board A: commander (ATmega2560)"]
    direction TB
    CON[USART0 console<br/>line editor, commands] --> CMD[commander<br/>stop-and-wait ARQ]
    CMD --> FA[framing<br/>COBS + length + CRC]
  end
  subgraph B["Board B: evaluator (ATmega2560)"]
    direction TB
    FB[framing<br/>COBS + length + CRC] --> RSP[responder<br/>duplicate cache]
    RSP --> EV[expression evaluator<br/>shunting-yard]
    RSP --> LOG[USART0 log]
  end
  FA -- "USART1 TX → RX, 38400 8N1" --> FB
  FB -. "USART1 TX → RX" .-> FA
```

The code is split so that everything except register access can be tested on a PC:

| Layer | Directory | Depends on hardware? |
|---|---|---|
| Evaluator, formatter, CRC, COBS, packets, ARQ state machines | `core/` | No. Portable C99, all I/O through a `link_io_t` struct of function pointers |
| UART driver, timers, watchdog, stack painting, two `main`s | `firmware/` | Yes (ATmega2560) |
| Two-board simulator running the real ELF files | `sim/` | Emulated |
| Unit, property, fuzz, oracle and soak tests | `test/`, `tools/` | No |

### Request life cycle

```mermaid
sequenceDiagram
  participant U as Console (user)
  participant A as Board A
  participant B as Board B
  U->>A: "-sqrt(2+4.25*8)" + Enter
  A->>B: EVAL_REQ seq=1 (23 bytes on the wire)
  Note over B: evaluate (348 µs)<br/>cache reply under (seq, CRC)
  B->>A: EVAL_RSP seq=1 status=OK value=-6.0
  A->>U: "= -6.0"
  Note over A,B: if the reply is lost
  A->>B: EVAL_REQ seq=2
  B--xA: EVAL_RSP lost
  Note over A: 250 ms timeout
  A->>B: EVAL_REQ seq=2 (identical bytes)
  Note over B: same (seq, CRC): resend cached reply,<br/>do not evaluate again
  B->>A: EVAL_RSP seq=2
```

---

## 3. Key decisions and the alternatives rejected

### D1. Physical link: UART

| Option | For | Against | Verdict |
|---|---|---|---|
| **UART (chosen)** | Full duplex, so either side can talk at any time; point-to-point; 3 wires; every MCU has one; trivially observable with a USB-serial adapter or logic analyser | No addressing (fine for 2 nodes); no built-in error detection beyond the framing bit | ✅ |
| I²C | 2 wires, on every board | Master/slave: B cannot reply on its own and A would have to poll for the result; the Arduino Wire buffer is 32 bytes, smaller than a 120-character expression; bus lock-ups need recovery logic | ❌ |
| SPI | Fast, simple | Master-driven, so the same polling problem as I²C; 4 wires; no framing | ❌ |
| CAN | What many spacecraft buses actually use; hardware CRC, arbitration, retransmission | Needs a CAN controller and transceiver per board (e.g. MCP2515 + TJA1050); 8-byte frames need a segmentation layer (ISO-TP) for a 120-byte expression | ❌ for the PoC, ✅ as the natural next step |
| RS-485 | Differential, long cable runs, noise immunity | Needs transceivers; half duplex; same framing problem as UART | ❌ for the PoC |

UART puts the reliability problem squarely in software (framing, integrity, retries), which is the part this task is assessing. The protocol layer would carry over to RS-485 unchanged.

**Baud rate: 38400.** At 16 MHz the UART divider gives 38461.5 baud, +0.16% error. 57600 is −0.8% and 115200 is +2.1%; a UART receiver tolerates roughly ±2–3% *total* between both ends, and the two boards could be clocked differently (e.g. a crystal and a ceramic resonator). At 38400 the worst-case 128-byte frame takes 33 ms on the wire, far inside the timeout budget. Speed isn't the constraint here; margin is.

### D2. Board: ATmega2560 (Arduino Mega 2560)

| Option | For | Against | Verdict |
|---|---|---|---|
| **ATmega2560 (chosen)** | 4 hardware UARTs, so the console and link don't share one; 8 KB RAM; cheap and common; runs cycle-accurately in simavr | 8-bit and slow; `double` is 32-bit | ✅ |
| ATmega328P (Uno/Nano) | Most common board; TinkerCAD supports it | **One UART**, already used by USB. The link would need SoftwareSerial, which bit-bangs with interrupts disabled while sending and so can't receive at the same time. That's a poor base for a reliability-focused design. 2 KB RAM | ❌ |
| STM32 (e.g. Nucleo-F4) | Several UARTs, FPU, DMA, more realistic flight hardware; Renode can emulate it | Heavier toolchain; simulating two STM32s talking to each other is more setup than simavr | ❌ for now; the `core/` layer ports unchanged |
| ESP32 | Fast, cheap, dual core | The RTOS and Wi-Fi stack add noise; not representative of flight MCUs | ❌ |

### D3. Framing: COBS with `0x00` delimiters

| Option | Problem it has | Verdict |
|---|---|---|
| Newline-terminated ASCII (`"-sqrt(2)\n"`) | The obvious first idea, and human-readable. But it has no integrity check, can't carry binary (the float result), and a corrupted `\n` merges two messages | ❌ |
| Length-prefixed (`[len][data][crc]`) | A corrupted length byte makes the receiver consume the wrong number of bytes and lose sync until a timeout or heuristic resync | ❌ |
| SLIP / HDLC byte stuffing | Works, but escaping can double the frame size in the worst case | ❌ |
| **COBS (chosen)** | Removes every `0x00` from the payload with a fixed overhead of at most 1 byte per 254, so `0x00` is an unambiguous delimiter. A receiver that loses sync recovers at the very next `0x00` | ✅ |

Each frame is sent as `0x00 | COBS(packet) | 0x00`. The leading delimiter flushes any partial garbage the receiver may be holding (for example noise from a cable being plugged in), so the first good frame after a glitch is never lost.

### D4. Integrity: CRC-16/CCITT-FALSE plus an explicit length byte

CRC-16/CCITT-FALSE (poly `0x1021`, init `0xFFFF`) is the CRC used by the CCSDS telecommand/telemetry frame standards. An exhaustive analysis (§7) shows that on a maximum-size 1000-bit frame it detects **every** 1-, 2- and 3-bit error, and misses 9.2 × 10⁻⁵ of 4-bit errors. An 8-bit checksum misses many 2-bit errors. CRC-32 would add little for 125-byte frames and costs 2 more bytes per frame.

**The length byte was not in the first version, and leaving it out was a real bug.** Hamming-distance guarantees only apply to errors that keep the frame length. A single bit flip turning the trailing delimiter `0x00` into `0x01` makes COBS decode *the original packet plus one `0x00` byte*. For a CRC with no output XOR, `crc(M ‖ crc_hi) = crc_lo << 8` for every message M, so the extended frame always passes. It was verified 100,000 out of 100,000 times. The receiver then hands a corrupted request to the evaluator. The lossy-link soak test found this (§7.3). An explicit length field in the header rejects these frames. CCSDS space packets likewise carry an explicit length field.

### D5. Reliability: stop-and-wait ARQ with an idempotent responder

| Option | Verdict |
|---|---|
| Fire-and-forget | Fails R4: a lost byte means a lost answer with no indication | ❌ |
| Sliding-window ARQ | More throughput, much more state; pointless when a human types one expression at a time | ❌ |
| NACKs from B on a bad CRC | If the CRC is bad, the sequence number can't be trusted either, so it's unclear what to NACK. The timeout covers it | ❌ |
| **Stop-and-wait (chosen)** | One outstanding request. A retransmits the identical frame after 250 ms and gives up after 4 sends (1 s), reporting the failure | ✅ |

Two details matter here:

- **Duplicate suppression.** If B's reply is lost, A retransmits. B recognises the retransmission and resends its cached reply instead of evaluating again. Evaluation is pure here, but on a real spacecraft the "request" might be "fire thruster" or "erase flash", so the pattern matters.
- **The cache key is `(sequence number, request CRC)`, not just the sequence number.** If A reboots, its sequence number restarts at 0. With a sequence-only key, B would answer the first post-reboot expression with the cached answer to a *different* expression. `test_link.c::test_commander_reboot` covers this.

**Timeout: 250 ms.** The worst-case round trip on hardware is the 128-byte request (33.3 ms) plus the 16-byte reply (4.2 ms) plus the worst evaluation measured on the target (8.3 ms), about 46 ms. 250 ms gives more than 5× margin. In simulation, where the UART runs 2.2× slower (§7.4), the worst observed round trip was 89 ms, still well inside.

**Give-up window ≈ watchdog period (known trade-off).** 4 × 250 ms = 1 s, the same as B's watchdog timeout. So a request in flight while B is resetting is reported as failed rather than silently retried until B is back; the e2e test shows exactly this. Extending the window to ride through a reset delays detection of a genuinely dead link, so the choice is deliberate. It's easy to change (`LINK_MAX_ATTEMPTS`).

### D6. Evaluator algorithm: shunting-yard, not recursive descent

This is the central software decision.

| Option | For | Against | Verdict |
|---|---|---|---|
| Recursive descent | The most natural way to write a parser: one function per grammar rule, easy to extend, good error messages | Stack depth grows with nesting. `((((((1))))))` recurses four functions per level; on the Mega that's ~4 KB at 120 characters, and on an Uno (2 KB RAM) a malicious or corrupted input overflows the stack and corrupts memory. Recursion is banned by JPL Power of Ten rule 1 and MISRA C rule 17.2 | ❌ on the board; ✅ kept as a **test oracle** (`test/ref_eval.c`) |
| **Shunting-yard, two-stack form (chosen)** | Iterative. Memory is two fixed arrays (40 operators + 40 operands, 240 bytes) on the caller's stack, so the worst case is known at compile time. Inputs that are too deep get a clean `expression nested too deeply` error instead of a crash | Precedence and unary-minus handling are less obvious than in recursive descent | ✅ |
| Parse on A, send bytecode/RPN to B | B becomes a tiny stack machine | The brief says B evaluates the expression; splitting the language across two boards means two sources of truth | ❌ |
| `eval` via an embedded interpreter (e.g. TinyExpr, a Lua port) | Less code to write | Heap allocation, recursion, and a large footprint; the problem is small enough to own end to end | ❌ |

The recursive-descent version was written first because it's the fastest way to pin the grammar down. Rather than throw it away, it became an independent implementation to fuzz the production one against (§7.2). The two share no code beyond the status enum.

### D7. Numbers: binary32 everywhere, raw float bits on the wire

- **avr-gcc's `double` is 32 bits** (`__SIZEOF_DOUBLE__ == 4`), so the board can only ever do single-precision maths. The host tests therefore also use `float`. Testing a 64-bit build on the PC would test arithmetic the board doesn't have.
- **The expression goes over the wire as text**, as the brief specifies, and because it's human-readable on a logic analyser.
- **The result goes back as 4 raw IEEE-754 bytes (little-endian), not text.** That's exact, compact, and keeps formatting a presentation concern on A. A status byte, error position and B's measured evaluation time travel with it.
- **Integer powers use square-and-multiply.** avr-libc's `pow()` gives `2^10 = 1023.999` (§7.3). Square-and-multiply is exact whenever the result is representable and behaves identically on every platform. Non-integer exponents still use `powf`.
- **Formatting is exact.** avr-libc's `printf` has no `%f` without a bigger library, and a first float-based formatter mis-rounded (`1/3 → 0.3333334`). `core/numfmt.c` converts the float exactly using a 288-bit integer built from 16-bit limbs (so only 32-bit arithmetic is needed on the AVR), then rounds half-up to 7 significant digits.

### D8. Grammar semantics

| Question | Decision | Why |
|---|---|---|
| `-2^2` | `-4` | Matches maths notation and Python's `-2**2`; unary minus binds looser than `^` |
| `2^3^2` | `512` (right-associative) | Mathematical convention |
| `2(3)`, `2pi` | Syntax error | Implicit multiplication is ambiguous (`2e3`?), so it's rejected with the position |
| `sqrt 4` | Error: `expected '(' after function name` | Explicit is safer than guessing |
| `SQRT(9)` | Allowed | Case-insensitive names cost nothing |
| `1/0`, `sqrt(-1)`, `ln(0)`, `(-8)^(1/3)` | Distinct errors with the position of the operator or function | The user sees *what* failed and *where*; an evaluator never returns `inf`/`nan` as a successful result |
| `1e-50` | `0.0` | Underflow to zero isn't an error; overflow is |
| `inf`, `nan`, `0x10` | Rejected | Numeric literals are validated by hand before `strtof`, which would otherwise accept all three |

### D9. Firmware structure: bare-metal superloop

| Option | Verdict |
|---|---|
| Arduino core (`Serial`, `millis()`) | Convenient, but hides the interrupt and buffer behaviour this task is about, and Arduino's `Serial` RX buffer is 64 bytes, smaller than one maximum frame | ❌ |
| FreeRTOS | Two tasks would work, but it adds scheduling, priorities and stack sizing for a problem with one event loop | ❌ |
| **Superloop + interrupts (chosen)** | Each loop pass services the console, drives the ARQ state machine and kicks the watchdog; nothing blocks for longer than one UART byte | ✅ |

Supporting pieces:

- **ISR-driven UART with 256-byte RX/TX rings.** The ATmega's USART only buffers 2 bytes, so while B is evaluating, a polled driver would overrun after about 0.5 ms at 38400 baud. 256-entry rings indexed by `uint8_t` wrap for free, and the single-byte indices are atomic between ISR and main loop. The driver counts framing errors, overruns and ring overflows.
- **Timer0** provides a 1 ms tick for timeouts. **Timer1** is a free-running stopwatch at 4 µs resolution; because 65536 × 4 µs = 2¹⁸ µs, `TCNT1 << 2` stays a continuous counter modulo 2¹⁶.
- **Watchdog (1 s)** with the reset cause captured in `.init3`, before the C runtime runs: after a watchdog reset the watchdog stays armed with its shortest timeout and would otherwise reset the board again before `main` could reconfigure it.
- **Stack painting** in `.init1` fills free RAM with `0xC5` so the peak stack depth can be measured at runtime (`stats`).
- **Strings live in flash** (`PSTR`). On AVR, ordinary `const` data is copied into the 8 KB of RAM at boot.

### D10. Verification without hardware: simavr

| Option | For | Against | Verdict |
|---|---|---|---|
| TinkerCAD | Suggested in the brief; visual | Uno only (so SoftwareSerial, see D2), single-file sketches, closed simulator, can't be scripted or run in CI, and no fault injection | ❌ |
| Wokwi | Nice UI, supports the Mega | Running two boards headless in CI behind a custom fault-injecting channel was easier to build on simavr's C API | ❌ |
| Renode | Used in industry, scriptable, models multi-node systems | Aimed at ARM/RISC-V-class MCUs rather than AVR | ❌ (the choice if moving to STM32) |
| Host-only tests | Fast | Tests a PC build, not the firmware; would have missed both target-only bugs | Necessary, not sufficient |
| **simavr (chosen)** | Executes the **exact ELF files** that would be flashed, at instruction level, with models of the USART, timers and watchdog. The C API lets two cores be wired together through a programmable channel | Its UART timing is approximate (§7.4); no electrical effects | ✅ |

`sim/twin_sim.c` loads both ELF files into two `atmega2560` cores, runs them in lock-step on simulated time, wires A.USART1 ↔ B.USART1 through a channel model (bit-error rate, byte loss, outages), and connects A's console to the terminal or a script. It runs at about 1.7× real time, or exactly 1.0× with `--realtime` for live demos.

---

## 4. Protocol specification

### Frame

```
0x00 | COBS( ver|type | seq | len | payload[len] | crc_hi | crc_lo ) | 0x00
```

| Field | Size | Meaning |
|---|---|---|
| `ver|type` | 1 | High nibble: protocol version (1). Low nibble: packet type |
| `seq` | 1 | Chosen by A, echoed by B. Increments per new request, not per retransmission |
| `len` | 1 | Payload length, 0–120. Must equal the decoded frame length minus 5 |
| `payload` | 0–120 | See below |
| `crc` | 2 | CRC-16/CCITT-FALSE over `ver|type … payload`, big-endian |

Maximum frame: 125 bytes raw, 126 after COBS, 128 on the wire with both delimiters.

| Type | Direction | Payload |
|---|---|---|
| `1 EVAL_REQ` | A → B | ASCII expression, 1–120 bytes, not NUL-terminated |
| `2 EVAL_RSP` | B → A | `status u8 | value f32 LE | err_pos u8 | eval_us u16 LE` (8 bytes) |
| `3 PING` | A → B | empty |
| `4 PONG` | B → A | `protocol_version u8 | max_expression_len u8` |

`status` is `expr_status_t` (`core/expr.h`): 0 is OK, and the others are syntax, domain, division by zero, overflow, too long, too deep, and so on. A rejects replies whose status is out of range, or which claim OK with a non-finite value. That's a second line of defence behind the CRC.

### Worked example (from the protocol tests)

```
EVAL_REQ seq=1 "-sqrt(2+4.25*8)"
  packet  11 01 0F 2D 73 71 72 74 28 32 2B 34 2E 32 35 2A 38 29 | 71 F3
  wire    00 15 11 01 0F 2D 73 71 72 74 28 32 2B 34 2E 32 35 2A 38 29 71 F3 00   (23 bytes)

EVAL_RSP seq=1 OK -6.0 (0xC0C00000), eval 348 µs
  packet  12 01 08 00 00 00 C0 C0 00 5C 01 | BC D4
  wire    00 04 12 01 08 01 01 03 C0 C0 05 5C 01 BC D4 00                        (16 bytes)
```

### State machines

**Commander (A):** `IDLE → (send) → WAITING`. In `WAITING`, a valid reply with the matching `seq` and type completes the request. A reply with a different `seq` is counted as stale and ignored. On a timeout, the identical frame is resent while `attempts < 4`; otherwise the request ends with `LINK_EV_FAILED`.

**Responder (B):** for each valid `EVAL_REQ`, if `(seq, crc)` equals the cached pair, resend the cached reply; otherwise evaluate, cache, and reply. `PING` always gets a `PONG`. Invalid frames are dropped silently and A's timeout handles them.

---

## 5. Evaluator

```
expr    := sum
sum     := product (('+' | '-') product)*         left-assoc
product := unary (('*' | '/') unary)*             left-assoc
unary   := ('+' | '-') unary | power
power   := primary ('^' unary)?                   right-assoc
primary := number | constant | func '(' expr ')' | '(' expr ')'
```

| Precedence | Operators | Associativity |
|---|---|---|
| 4 (highest) | `^` | right |
| 3 | unary `-` | right (prefix) |
| 2 | `* /` | left |
| 1 | `+ -` | left |

**Algorithm.** A single left-to-right scan with an `expect_operand` flag that decides whether `-` is unary or binary. Operators are applied as soon as precedence allows (the two-stack form of shunting-yard), so no RPN queue is built. A function name pushes a function marker and a `(`; the matching `)` applies the function.

**Bounds.** Input ≤ 120 bytes (`EXPR_MAX_LEN`). Each stack holds 40 entries (`EXPR_STACK_DEPTH`), enough for about 40 levels of nested parentheses. Every push is checked, and overflowing returns `EXPR_ERR_TOO_COMPLEX`, never a crash. The evaluator's working set is about 240 bytes on the stack; the measured peak stack for the whole of board B is 544 bytes.

**Errors** carry the 0-based column of the offending character, operator or function name. Board A prints a caret under it:

```
> 5 + 1/(3-3)
       ^
error: division by zero
```

**Precision.** binary32 gives about 7 significant decimal digits. `0.1+0.2` prints as `0.3`. Transcendental functions come from each platform's libm: on the target `tan(0.5)` prints `0.5463024` and on the host `0.5463025`, a last-digit difference the e2e test reports separately from exact matches.

---

## 6. Firmware

| File | Responsibility |
|---|---|
| `board.c` | Stack painting (`.init1`), reset-cause capture and watchdog disable (`.init3`), init, RAM statistics |
| `uart.c` | Both USARTs: ISR-driven rings, error counters, U2X divider calculation |
| `clock.c` | Timer0 1 ms tick, Timer1 4 µs stopwatch |
| `console.c` | Output helpers (flash strings), line editor with echo, backspace and CR/LF handling |
| `link_port.c` | Binds `core/link.c` to USART1 and the timers |
| `commander_main.c` | Board A: start-up ping, prompt, commands (`help`, `stats`, `ping`, `verbose`), result and caret printing |
| `evaluator_main.c` | Board B: answer requests, log each one, `stats`, and the `hang` fault injection |

**Memory** (avr-size, then measured at runtime after the full e2e run):

| | Flash | Static RAM | Peak stack | Free RAM never touched |
|---|---|---|---|---|
| A (commander) | 9,732 B (3.7%) | 2,056 B | 346 B | 5,790 B |
| B (evaluator) | 14,858 B (5.7%) | 2,172 B | 544 B | 5,476 B |

Static RAM is mostly the four 256-byte UART rings and the packet buffers. Peak stack on B includes the evaluator, framing and the formatter's big-integer buffers (~110 bytes).

**Timing on the target** (B's Timer1, measured in simulation, which models instructions cycle-accurately):

| | Evaluation time |
|---|---|
| Median over the e2e expressions | 200 µs |
| `-sqrt(2+4.25*8)` | 348–360 µs (varies with how many UART/timer interrupts land inside the measurement) |
| 14 transcendental calls in one expression | 3.6 ms |
| 23 chained fractional powers (worst found) | 8.3 ms |

### Wiring for real boards

| Board A (Mega) | | Board B (Mega) |
|---|---|---|
| pin 18 (TX1) | → | pin 19 (RX1) |
| pin 19 (RX1) | ← | pin 18 (TX1) |
| GND | — | GND |

Both run at 5 V, so no level shifting is needed. Each board's USB port is its console at 115200 baud. Flash with `make -C firmware flash-a PORT=…` and `flash-b`.

---

## 7. Validation

### 7.1 Test inventory

| Test | What it checks | Scale | Result |
|---|---|---|---|
| `test_expr` | Precedence, associativity, unary minus, every function, every error code and its position, length and nesting limits, embedded NUL, non-NUL-terminated input, formatter vectors, formatter round-trip sweep | 316 checks + 200k-value sweep | pass |
| `test_proto` | CRC check value; **exhaustive** 1/2/3-bit error detection; COBS reference vectors and 20k random round trips; every payload length 0–120; corrupted, dropped, split, oversize and runt frames; wrong version; length mismatch; the delimiter-flip regression; 2M random bytes | 60,444 checks | pass |
| `test_link` | Both state machines through a simulated 38400-baud channel: lost reply served from cache, total outage (gives up at exactly 1000 ms then recovers), commander reboot, reply slower than the timeout, sequence wrap, busy rejection, soak at four noise levels | 12,158 checks | pass |
| `make soak` | 1,000,000 requests at BER 10⁻³ + 1% byte loss | 1M requests | **0 wrong answers** |
| `fuzz_diff` | Shunting-yard vs recursive descent: generated, mutated and random inputs, under ASan/UBSan | 569,250 inputs | 0 disagreements, bit-exact |
| `oracle.py` | (a) Python's own parser in float64 vs the C evaluator, each expression with a first-order float32 forward-error bound; (b) formatter vs an exact `Decimal` reference | 20,005 expressions; 200,927 floats | worst error 0.95× its bound; formatter exact |
| `e2e.py` | **Real firmware on two simulated ATmega2560s**: 63 expressions typed on A's console and checked against the host build; two noise levels; 800 ms link outage; B hangs and is reset by its watchdog | 5 scenarios | pass |

### 7.2 Why three evaluators

A test vector can only check what its author thought of. Three independent implementations of the same grammar catch different classes of mistake:

- **Shunting-yard vs recursive descent** (`fuzz_diff`) must agree **bit for bit**, including which runtime error fires first. This catches precedence, associativity and unary-minus bugs on inputs nobody would write by hand.
- **C vs Python** (`oracle.py`) uses a parser written by other people. Because Python computes in float64, each generated expression carries a propagated float32 error bound, and sub-expressions where float32 can't reliably decide a sign or domain (e.g. `sqrt` of something within its own error of zero) are regenerated. The worst observed difference is 0.95× its bound, so the bound is tight and the evaluator behaves exactly as single-precision arithmetic predicts.
- **Host vs target** (`e2e.py`): the same C code compiled by avr-gcc against avr-libc, running on the simulated MCU. This is where `pow` broke.

### 7.3 Bugs the tests found

| # | Symptom | Found by | Root cause | Fix |
|---|---|---|---|---|
| 1 | `1/3` printed `0.3333334`; `2*pi` printed `6.283186` | `test_expr` vectors and round-trip sweep | The formatter scaled by 10ᵏ in float, which rounds *before* the final rounding (at ~6×10⁶ a float only has 0.5 resolution) | Exact big-integer conversion |
| 2 | **4 wrong answers in 4,000 requests** on the two harshest simulated links, far above CRC-16's ~2⁻¹⁶ miss rate | `test_link` soak | Trailing delimiter `0x00 → 0x01` gives packet + `0x00`, which always passes a no-xorout CRC (D4) | Explicit length byte. 0 wrong answers in 1M requests since; 2,288 frames in that run were rejected *only* by the length check |
| 3 | **`2^10 = 1023.999` on the board**, while all host tests passed | `e2e.py` on simavr | avr-libc `pow()` is `exp(y·ln x)` in single precision; glibc `powf` is correctly rounded | Square-and-multiply for integer exponents in both evaluators |
| 4 | A typed 119-character line arrived as `…1+1++` | `e2e.py` | **Simulator**, not firmware: simavr's own UART input FIFO overflowed because the harness typed faster than simavr's UART model drains | Harness honours simavr's XON/XOFF; e2e now fails on any simulator-reported overrun |
| 5 | 21 "mismatches" between C and Python | `oracle.py` | **Oracle bug**: negating `a-b` was emitted as `-a-b` | Generator fixed. C was right for the string it was given |

Bugs 4 and 5 were in the test tooling. Every mismatch was traced to its cause before anything was changed, and in those two cases the right fix was to the test, not the code under test.

### 7.4 Limits of the evidence

- **simavr's UART timing is approximate.** Measured spacing between link bytes is 9,152 cycles; the real figure at 38400 baud with U2X is 4,160. simavr 1.6 uses (UBRR+1)·16·11 cycles per byte, ignoring U2X and counting a parity slot. Simulated wire times are therefore 2.2× too long, which makes the timeout checks conservative, and hardware round trips should be about half the simulated ones. It does mean the simulator can't confirm the baud divider is right; only hardware or a logic analyser can.
- **No hardware run yet.** Not covered: electrical behaviour, the actual clock tolerance between two boards, Arduino bootloader timing on reset, flashing with avrdude, and long-duration operation. Known hardware risks to check:
  - Some older Mega 2560 bootloaders don't handle watchdog resets and loop on reset after a WDT event.
  - Bootloaders often clear `MCUSR`, so the reset cause may read "unknown" on real boards. The firmware says so explicitly.
- **Noise model.** The channel flips bits independently and drops whole bytes. Real UART faults also include framing errors and bursts; bursts up to 16 bits are within CRC-16's guaranteed detection, but this hasn't been tested on a physical line.
- **libm differences** between avr-libc and glibc in the last displayed digit are reported, not hidden.

---

## 8. Limitations and next steps

| Area | Now | Next |
|---|---|---|
| Physical layer | UART on a bench | CAN (with ISO-TP segmentation) or RS-485 for noise immunity, and CCSDS Space Packet headers |
| Hardware | ATmega2560 in simavr | Two physical Megas with a logic analyser on the link; then an STM32 port (the `core/` layer is portable) with Renode for multi-node simulation |
| Precision | binary32, about 7 digits | Software binary64 on AVR if needed, or a target with a double-precision FPU |
| RAM | `expr_strerror` strings and the function table live in RAM on AVR (~0.4 KB) | Move them to `PROGMEM` behind a small portability macro |
| Reliability | CRC-16, stop-and-wait | CRC-32 for longer frames; ride-through of a B reset (give-up window longer than watchdog plus boot time) if that trade-off is preferred |
| Throughput | One request in flight | Request pipelining with a window, if the use case ever needs it |
| Observability | `stats` counters on both consoles | Periodic housekeeping telemetry packet from B to A |
