# expr-link

Two microcontrollers talking over a serial link. Board A sends an arithmetic expression, board B works it out and sends the result back. Corrupted, dropped or cut bytes never turn into a wrong answer.

```
A| > -sqrt(2+4.25*8)
B| [seq 1] -sqrt(2+4.25*8) = -6.0  (348 us)
A| = -6.0
```

Written in C for two Raspberry Pi Pico 2 W boards or two Arduino Mega 2560s. The Pico version runs on real boards, the Mega version in a simulator (simavr).

Author: Neev Chavla

## Run it on the PC

```sh
sudo apt-get install build-essential python3 gcc-avr avr-libc binutils-avr libsimavr-dev libelf-dev pkg-config

make test     # unit tests, link tests and fuzzing
make e2e      # the Mega firmware on two simulated boards
make demo     # type expressions into board A yourself
```

## Run it on two Picos

| Board A | Board B |
|---|---|
| pin 6 (TX) | pin 7 (RX) |
| pin 7 (RX) | pin 6 (TX) |
| pin 8 (GND) | pin 8 (GND) |

Needs `cmake`, `arm-none-eabi-gcc` and [pico-sdk](https://github.com/raspberrypi/pico-sdk) 2.x.

```sh
export PICO_SDK_PATH=/path/to/pico-sdk
make pico     # then copy commander.uf2 to board A and evaluator.uf2 to board B
make hwtest   # checks both boards over USB
```

### Screens (optional)

A 128x64 SSD1306 I2C screen on each board. A shows what you type, B shows the answer. Both boards work the same without one.

| Screen | Each Pico |
|---|---|
| GND | pin 28 |
| VCC | pin 36 (3.3 V) |
| SCL | pin 27 |
| SDA | pin 26 |

### Current sensor (optional)

An INA219 on board B measures the current going to its screen and shows it in the corner. Feed the screen's VCC from VIN- instead of pin 36.

| INA219 | Board B |
|---|---|
| VIN, VIN+ | pin 36 (3.3 V) |
| GND | pin 28 |
| SCL | pin 25 |
| SDA | pin 24 |
| VIN- | screen VCC |

### Logic analyser (optional)

Any 8-channel 24 MHz analyser that sigrok knows. CH0 on A pin 6, CH1 on A pin 7, GND on A pin 8.

```sh
sudo apt-get install sigrok-cli pulseview
make capture               # sends an expression, records the wires, prints every frame
make capture EXPR="1/3"
pulseview build/link.sr    # the same recording as a waveform
```

Wiring and flashing for the Megas is in [DESIGN.md](DESIGN.md).

## Results

| Test | Result |
|---|---|
| Two real Picos | 63 expressions match the PC, 6,000 of 6,000 random sums correct, recovers when board B hangs |
| Simulated Megas, clean and noisy link | no wrong answers |
| 1,000,000 requests over a very noisy link | no wrong answers |
| Fuzzing against a second evaluator | 569,250 inputs, all identical |

It takes `+ - * / ^`, brackets, `sqrt abs sin cos tan ln log exp`, `pi` and `e`. Type `help` on board A for the rest.

More: [design and protocol](DESIGN.md), [iteration log](docs/LOG.md), [sample session](docs/sim-session.txt)
