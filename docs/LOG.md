# Iteration log

A chronological record of how the design evolved: what was tried, what broke, how it was diagnosed and what changed. Decisions and their alternatives are explained in [`DESIGN.md`](../DESIGN.md); this file covers the path taken to get there.

---

## 0. Framing the problem

- The brief is small (two boards, one calculator), but the context is spacecraft subsystems. That shifted the priority from "can it compute `-sqrt(2+4.25*8)`" to **"can a corrupted, lost or delayed message ever produce a wrong answer, and does everything recover by itself?"** Requirements R4–R7 in DESIGN.md come from that.
- No hardware was available. Rather than build in TinkerCAD (Uno only, not scriptable), the plan was to keep every piece of logic in portable C so it could be tested hard on a PC, then run the **real firmware binaries** in an instruction-level AVR simulator (simavr) for end-to-end tests.
- Board choice followed from the link: an Uno has one UART and it's taken by USB, so the inter-board link would need SoftwareSerial. The Mega 2560 has four hardware UARTs.

## 1. Evaluator

**Iteration 1.1: recursive descent.** One function per grammar rule. Quick to write and good for pinning down the semantics: `-2^2 = -4`, right-associative `^`, no implicit multiplication, errors with a column number.

**Problem:** stack depth grows with nesting, about four call frames per `(`. That's fine on a PC, but unbounded on an MCU with 8 KB of RAM (and 2 KB on an Uno). Recursion is also excluded by the usual flight-software coding rules (JPL Power of Ten rule 1, MISRA C 17.2).

**Iteration 1.2: shunting-yard with fixed stacks.** Iterative, with two 40-entry arrays and every push bounds-checked. Over-deep input returns `expression nested too deeply` rather than overflowing the stack. The recursive-descent version was **kept as an independent oracle** for differential fuzzing instead of being deleted.

**Finding: `double` is 32-bit on AVR.** `avr-gcc -dM -E` shows `__SIZEOF_DOUBLE__ 4`. The host build was switched to `float` too (`core/num.h`), so the PC tests exercise the same arithmetic the board will run.

## 2. Number formatting

avr-libc's `printf` has no `%f` unless a larger printf library is linked, and host and target `printf` would round differently anyway. So a shared formatter was written.

**Iteration 2.1:** scale the float into `[10⁶, 10⁷)` by multiplying by an exact power of ten, then round to an integer.

**Problem (test_expr):** `1/3` printed `0.3333334`, `2*pi` printed `6.283186`, and `FLT_MAX` printed `3.402824e+38`. The round-trip sweep flagged `1.0576734e-05` too.

**Diagnosis:** around 6×10⁶ a float only has 0.5 resolution, so the scaling step itself rounded. The value being rounded to 7 digits had already been rounded once (`0.33333334 × 10⁷ → 3333333.5`).

**Iteration 2.2:** exact conversion. Every binary32 is `m·2ᵉ`; multiplied by 2¹⁴⁹ it becomes an integer of at most 277 bits. That's held in 18 × 16-bit limbs, so only 32-bit arithmetic is needed (which AVR has); the integer and fraction parts are split and digits generated exactly. It was then validated against Python's `Decimal` on about a million random floats plus every power-of-ten boundary: **0 mismatches**.

## 3. Link layer

**Iteration 3.1:** COBS framing, CRC-16/CCITT-FALSE, `[type][seq]` header, stop-and-wait ARQ (250 ms timeout, 4 attempts), and a responder cache keyed on `(seq, CRC)` so a retransmitted request is answered from cache rather than evaluated twice.

The cache key was deliberately `(seq, CRC)` rather than `seq` alone, after thinking through a commander reboot: A restarts at seq 0, and with a seq-only key B would replay the cached answer to the *previous* expression. Test `test_commander_reboot` covers it.

**Test harness:** both state machines run unmodified against a simulated 38400-baud channel (1 ms ticks, about 4 bytes/ms) that flips bits, drops bytes, adds latency or cuts the line.

**Problem (test_link soak):** clean and mildly noisy links were perfect, but at BER 10⁻³ with 1% byte loss there were **3 wrong answers in 3,000 requests** (and 1 in 1,000 at the harshest level). CRC-16 should miss about 1 in 65,536 corrupted frames; with about 430 CRC failures that predicts essentially zero escapes, so this wasn't bad luck.

**Diagnosis:** instrumented the failures to print what B actually received:

```
WRONG ANSWER for "-sqrt(2+4.25*8)" | B received len=16 '-sqrt(2+4.25*8)b' crc=2800
WRONG ANSWER for "ln(e)"           | B received len=6  'ln(e)·'           crc=7400
```
(`·` is a non-printing byte.)

Each time B got **one extra byte**, and the "CRC" field ended in `0x00`. The trailing delimiter had taken a single bit flip, `0x00 → 0x01`, so the frame ran on until the next frame's leading `0x00`. COBS decodes a trailing `0x01` code byte as "append one zero", giving `packet ‖ 0x00`. The receiver then treats the last two bytes, `crc_lo 0x00`, as the CRC of `packet ‖ crc_hi`. For a CRC with no final XOR this always matches: after feeding `crc_hi` the register holds `0x00‖crc_lo`, and eight shifts with a clear top bit just give `crc_lo << 8`. A quick Python check confirmed it: **100,000 out of 100,000** random messages behave this way.

The CRC's Hamming-distance guarantee is real, but it only covers errors that keep the frame the same length. Framing errors change the length.

**Iteration 3.2:** added a **payload length byte** to the header; frames whose decoded size disagrees with it are rejected (`PROTO_RX_ERR_LENGTH`). Regression tests cover both the delimiter flip and the CRC property itself, so a later "simplification" can't quietly remove the length byte.

**Result:** 0 wrong answers since. `make soak` runs 1,000,000 requests at BER 10⁻³ + 1% byte loss: 944,545 answered, 55,455 reported as failed, **0 wrong**. In that run, 2,288 frames passed the CRC and were rejected *only* by the length check, and each of those would have been a potential wrong answer in v3.1.

**Also corrected:** a test asserted ">2,900 of 3,000 succeed" on the harsh link, and it failed at 2,838. That threshold was a guess, not a requirement. At 1% byte loss plus 10⁻³ BER, a ~20-byte round trip fails about half the time, so roughly 6% of requests running out of 4 attempts is expected. The check was replaced with the property that matters: every request ends as either the correct answer or a reported failure.

**Then proved:** an exhaustive syndrome analysis (CRCs are affine, so an error pattern is undetected exactly when its bits' syndromes XOR to zero) shows that on a maximum-size 1000-bit frame **every 1-, 2- and 3-bit error is detected**, and 3,827,727 of the 4.14×10¹⁰ possible 4-bit errors are not (9.2×10⁻⁵). That runs in about 0.1 s as part of `test_proto`.

## 4. Oracles

**Differential fuzzing:** shunting-yard vs recursive descent on grammar-generated, mutated and random inputs, under ASan/UBSan, requiring bit-exact agreement. 0 disagreements on 569,250 inputs, first run.

**Python oracle, iteration 4.1:** generate random expressions, evaluate them with Python's own parser, compare.

**Problem:** 21 mismatches, for example `'-(55.102)-(38)': python=-17.1, C=-93.102`.

**Diagnosis:** the **oracle** was wrong. Negating the sub-expression `(55.102)-(38)` was emitted by string prefixing as `-(55.102)-(38)`, which means something different. C was correct for the string it was actually given. The generator now always parenthesises.

**Iteration 4.2:** one mismatch remained: `((28.142)-(9.66e4))/((49)-((.74)+(48.311)))`, off by 5×10⁻⁵ relative. The denominator cancels to −0.051, and the division amplifies float32's rounding error in it. That's correct single-precision behaviour, so a fixed tolerance was the wrong tool.

**Iteration 4.3:** each generated expression now carries a **first-order float32 forward-error bound**: half an ulp per operation, propagated through each operation's derivative. Sub-expressions where float32 can't reliably decide a sign or domain are regenerated. Over 100,000 expressions the worst difference is **0.98× its bound**, and the bound is tight.

## 5. Firmware and the simulator

Bare-metal ATmega2560: interrupt-driven USARTs with 256-byte rings, Timer0 millisecond tick, Timer1 microsecond stopwatch, watchdog, reset-cause capture in `.init3`, stack painting in `.init1`.

`sim/twin_sim.c` loads both ELF files into two simavr `atmega2560` cores, keeps them in lock-step, and wires A.USART1 ↔ B.USART1 through a channel model.

**First run:** both boards booted, A pinged B, and `-sqrt(2+4.25*8)` gave `= -6.0`. Also:

```
B| [seq 5] 2^10 = 1023.999  (452 us)
```

**Problem: `2^10 = 1023.999` on the target, though every host test passed.** avr-libc implements `pow(x, y)` as `exp(y·ln x)` in single precision; glibc's `powf` is correctly rounded. This is exactly the class of bug that host-only testing can't see.

**Fix:** integer exponents (|n| ≤ 10⁶) use square-and-multiply, which is exact whenever the result is representable and the same on every platform. Implemented independently in both evaluators so differential fuzzing still compares two separate pieces of code. Regression vectors were added (`2^10`, `2^24`, `10^-2`, `2^200` overflow).

**Problem: a 119-character input arrived at A as `1+1+…+1++`.** Characters were being lost.

**Diagnosis:** turning simavr's log level up to warnings showed `UART0: avr_uart_irq_input: RX buffer overrun`. That's simavr's *own* input FIFO, upstream of the AVR. The harness typed at nominal 115200, faster than simavr's UART model drains. The firmware's ISR and ring buffer never saw the bytes, so this was a harness bug, not a firmware bug.

**Fix:** the harness now honours simavr's `UART_IRQ_OUT_XON/XOFF` signals, the way a terminal with flow control would. The e2e test now fails if the simulator reports any overrun, so this can't recur silently.

**Problem: round trip for the longest input measured 89 ms; 38400 baud predicts about 42 ms.**

**Diagnosis:** measured the gap between consecutive link bytes in the simulator: **9,152 cycles**, against 4,160 expected at 38400 baud with U2X. That's exactly (UBRR+1)·16·11: simavr 1.6 ignores the U2X double-speed bit and counts a parity slot even with parity disabled. The same thing explains the console FIFO overflow above.

**Consequence:** simulated wire times are 2.2× too long. All timeout checks are therefore conservative, and real-hardware round trips should be about half the simulated ones. The simulator also can't validate the baud divider itself, so that's listed as a hardware check. It's documented in `twin_sim.c` and DESIGN.md §7.4.

**Watchdog test:** added a `hang` command to B's console (fault injection: stop kicking the watchdog). In simulation B hangs, A's in-flight request reports `no reply from board B after 4 attempts`, B is reset by its watchdog and boots with `reset: watchdog`, and A's next request succeeds after one retransmission while B finishes booting. Because the commander's give-up window (4 × 250 ms) equals the watchdog period, a request during a B reset is reported as failed rather than ridden through. That's a deliberate trade-off, recorded in DESIGN.md D5.

**Demo plumbing:** piping input into the simulator sent keystrokes before A had enabled its UART, so they were lost, as they would be on real hardware. Piped input is now fed line by line at A's prompt, and interactive typing is held until A's first prompt.

## 6. Final state

| Check | Result |
|---|---|
| Host unit, property and fuzz suites | pass (≈1.1 M checks) |
| Python oracle | 0 mismatches; worst error 0.95× its bound; formatter exact |
| 1M-request harsh-link soak | 0 wrong answers |
| Real firmware in simavr, clean link | 63 expressions: 62 exact, 1 last-digit libm difference (`tan(0.5)`) |
| Real firmware, noisy links | 0 wrong answers; failures reported explicitly |
| Outage and watchdog scenarios | reported, then recovered automatically |
| UART overruns, ring overflows | 0 |
| Peak stack | A 346 B, B 544 B, of about 6 KB free |

## 7. Open items

- Run on two physical Mega 2560s with a logic analyser on the link. Confirm the baud divider (which the simulator can't validate), the reset-cause reporting with the bootloader, and the watchdog behaviour with the installed bootloader version.
- Long-duration soak on hardware.
- Move remaining `core/` strings and tables to `PROGMEM`.
