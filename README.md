# expr-link

Two microcontrollers talking over a serial link. Board A sends an arithmetic expression, board B evaluates it and sends the result back. The link is built to cope with corrupted, dropped and cut bytes without ever returning a wrong answer.

```
A| > -sqrt(2+4.25*8)
B| [seq 1] -sqrt(2+4.25*8) = -6.0  (348 us)
A| = -6.0
A| > 5 + 1/(3-3)
A|        ^
A| error: division by zero
```

It's written in C for the ATmega2560 on two Arduino Mega 2560 boards, bare metal on avr-libc. Since no hardware was provided, the exact firmware binaries run on two simulated ATmega2560s using simavr, with their UARTs wired together through a channel that can inject faults.

Author: Neev Chavla

The design decisions, protocol and test results are in [DESIGN.md](DESIGN.md). The iteration log, including the bugs the tests found, is in [docs/LOG.md](docs/LOG.md), and a full console session from the simulated boards is in [docs/sim-session.txt](docs/sim-session.txt).

## Quick start

On Ubuntu or Debian:

```sh
sudo apt-get install build-essential python3 gcc-avr avr-libc binutils-avr libsimavr-dev libelf-dev pkg-config

make test        # host tests
make firmware    # build both firmware images
make e2e         # run the real firmware on two simulated boards
make demo        # type expressions into board A yourself
```

There's also `make demo-noisy` for the same demo over a lossy link, `make soak` which runs 1,000,000 requests over a harsh link and counts wrong answers, and `make size`.

### On real hardware

You need two Arduino Mega 2560 boards wired like this:

| Board A | | Board B |
|---|---|---|
| pin 18 (TX1) | → | pin 19 (RX1) |
| pin 19 (RX1) | ← | pin 18 (TX1) |
| GND | to | GND |

```sh
make -C firmware flash-a PORT=/dev/ttyACM0
make -C firmware flash-b PORT=/dev/ttyACM1
screen /dev/ttyACM0 115200
```

Board A's console is on its USB port at 115200 baud. Board B's console shows a log of every request it answers.

## What board A accepts

| | |
|---|---|
| Operators | `+ - * / ^`, brackets, unary `-` and `+` |
| Functions | `sqrt abs sin cos tan ln log exp` |
| Constants | `pi e` |
| Numbers | `42`, `4.25`, `.5`, `1.5e-3` |
| Limits | 120 characters, about 40 levels of nesting |
| Precision | single precision float, printed to 7 significant digits |

Errors say what went wrong and where, covering syntax errors, unbalanced brackets, unknown functions, division by zero, domain errors like `sqrt(-1)`, overflow, and input that's too long or nested too deeply.

Board A's console also takes `help`, `stats`, `ping` and `verbose`. Board B's console takes `stats` and `hang`, which stops kicking the watchdog on purpose so you can watch it recover.

## How it works

A frames each request as `0x00 | COBS(version/type, seq, length, payload, CRC-16) | 0x00` and sends it over USART1 at 38400 baud. B checks the CRC and the length, evaluates the expression with a shunting yard evaluator that uses no recursion and no heap, and replies with the status, the raw float, the error position and how long the evaluation took. If A doesn't get a valid reply within 250 ms it resends the same frame, up to 4 times, then reports the failure. B answers a resent request from a cache keyed on the sequence number and CRC, so it never evaluates the same request twice and never gives a rebooted A an old answer.

## Validation

| | |
|---|---|
| Real firmware in simulation, clean link | 63 expressions, 62 identical to the host build, and `tan(0.5)` differs in the last digit |
| Real firmware with a noisy link, an outage and a watchdog reset | no wrong answers, failures reported, recovers on its own |
| Soak test, 1,000,000 requests at a bit error rate of 10⁻³ and 1% byte loss | 0 wrong answers |
| CRC-16 checked exhaustively on a maximum size frame | every 1, 2 and 3 bit error detected |
| Differential fuzzing against a separate recursive descent evaluator | 569,250 inputs, bit exact agreement |
| Python oracle with float32 error bounds | 0 mismatches, formatter exact on about 200k floats |
| Footprint | A uses 9.7 KB flash and 346 B of stack, B uses 14.9 KB flash and 544 B of stack |

It hasn't been run on physical boards yet. Section 7.4 of DESIGN.md covers what the simulator can and can't prove.

## Repository layout

```
core/        evaluator, number formatter, CRC, COBS, packets, retry logic
firmware/    ATmega2560 drivers and the two main programs
sim/         two board simulator and end to end tests
test/        unit tests, link tests, fuzzer, reference evaluator, Python oracle
tools/       exprcli, the board's evaluator as a command line tool
docs/        iteration log and a sample console session
```
