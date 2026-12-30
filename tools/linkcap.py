#!/usr/bin/env python3
"""
linkcap.py - records the wires between the boards with a logic analyser and
prints every frame that went past.

  CH0 on A pin 6 (A talking)   CH1 on A pin 7 (B talking)   GND on A pin 8

usage:
  linkcap.py                       type an expression into board A and record it
  linkcap.py --expr "1/3"          the same with your own expression
  linkcap.py --manual 10           record 10 seconds while you type it yourself
  linkcap.py --read build/link.sr  decode an earlier recording

The recording is saved as build/link.sr, which PulseView opens. Recording needs
sigrok-cli and an fx2lafw analyser (most 24 MHz 8-channel ones). The frames are
decoded here from the raw 0s and 1s with none of the firmware's code, so it is
also a second opinion on the protocol.
"""
import argparse
import glob
import os
import re
import struct
import subprocess
import sys
import termios
import time
import zipfile

BAUD = 38400
RATE = 1_000_000
TYPES = {1: "request", 2: "answer", 3: "ping", 4: "pong"}
ERRORS = ["ok", "empty expression", "syntax error", "invalid character", "malformed number",
          "unknown function or constant", "expected '(' after function name", "unbalanced parentheses",
          "division by zero", "math domain error", "result out of range", "expression too long",
          "expression nested too deeply"]


def load(path):
    """samples (one byte each, bit 0 = CH0) and the sample rate, from a sigrok .sr file"""
    with zipfile.ZipFile(path) as z:
        meta = z.read("metadata").decode()
        rate = re.search(r"samplerate=(\d+)\s*(\w*)Hz", meta)
        size = re.search(r"unitsize=(\d+)", meta)
        if not rate or not size or size[1] != "1":
            raise SystemExit(f"{path} isn't an 8-channel recording")
        parts = [n for n in z.namelist() if re.fullmatch(r"logic-1(-\d+)?", n)]
        parts.sort(key=lambda n: int(n.split("-")[-1]))
        return b"".join(z.read(n) for n in parts), int(rate[1]) * {"": 1, "k": 10**3, "M": 10**6}[rate[2]]


def uart(samples, bit, rate, baud=BAUD):
    """(start time, value, framing ok) for each 8N1 byte on one channel"""
    line = samples.translate(bytes(b >> bit & 1 for b in range(256)))
    per_bit, out = rate / baud, []
    at = line.find(1)  # wait for an idle line
    while at >= 0:
        at = line.find(0, at)
        if at < 0 or at + 9.5 * per_bit >= len(line):
            break
        v = [line[int(at + (i + 0.5) * per_bit)] for i in range(10)]
        if v[0]:  # shorter than half a bit: a glitch
            at += 1
            continue
        out.append((at / rate, sum(b << i for i, b in enumerate(v[1:9])), bool(v[9])))
        at = line.find(1, int(at + 9.5 * per_bit))
    return out


def crc16(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = (crc << 1 ^ (0x1021 if crc & 0x8000 else 0)) & 0xFFFF
    return crc


def uncobs(data):
    out, i = b"", 0
    while i < len(data):
        n = data[i]
        if n == 0 or i + n > len(data):
            return None
        out += data[i + 1:i + n]
        i += n
        if n < 255 and i < len(data):
            out += b"\0"
    return out


def describe(raw):
    """(good, text) for the bytes between two zeros"""
    p = uncobs(raw)
    if p is None:
        return False, "broken frame (COBS)"
    if len(p) < 5:
        return False, "broken frame (too short)"
    if crc16(p[:-2]) != int.from_bytes(p[-2:], "big"):
        return False, "broken frame (CRC doesn't match)"
    kind, seq, size, body = p[0] & 15, p[1], p[2], p[3:-2]
    if p[0] >> 4 != 1 or size != len(body):
        return False, "broken frame (version or length)"
    text = f"{TYPES.get(kind, f'type {kind}'):8} seq {seq:3}"
    if kind == 1:
        text += "  " + body.decode("ascii", "replace")
    elif kind == 2 and size == 8:
        status, value, pos, us = struct.unpack("<BfBH", body)
        number = f"{value:.7g}"
        if number.lstrip("-").isdigit():
            number += ".0"  # the way the boards print it
        text += f"  = {number}" if status == 0 else f"  error at {pos + 1}: " + (
            ERRORS[status] if status < len(ERRORS) else str(status))
        text += f"  (worked out in {us} us)"
    return True, text


def frames(data):
    """(start, end, raw bytes) for whatever sits between zeros"""
    out, now = [], []
    for t, v, ok in data:
        if v == 0 and ok:
            if now:
                out.append((now[0][0], t + 10 / BAUD, bytes(b for _, b in now)))
            now = []
        else:
            now.append((t, v))
    if now:
        out.append((now[0][0], now[-1][0] + 10 / BAUD, bytes(b for _, b in now)))
    return out


def report(path, show_bytes=True):
    """print the recording. Returns (good frames, broken frames)"""
    samples, rate = load(path)
    found = []
    for bit, who in ((0, "A -> B"), (1, "B -> A")):
        data = uart(samples, bit, rate)
        bad = sum(not ok for _, _, ok in data)
        if bad:
            print(f"{who}: {bad} bytes with a bad stop bit")
        found += [(s, e, who, raw) for s, e, raw in frames(data)]
    if not found:
        idle = [samples[len(samples) // 2] >> b & 1 for b in (0, 1)] if samples else [0, 0]
        print("nothing was sent while recording.")
        if idle != [1, 1]:
            print("A resting wire should read 1, but " + " and ".join(
                f"CH{b} reads 0" for b in (0, 1) if not idle[b]) + ". Check that wire and GND.")
        return 0, 0
    found.sort()
    first, good = found[0][0], 0
    for start, end, who, raw in found:
        ok, text = describe(raw)
        good += ok
        print(f"{(start - first) * 1000:9.2f} ms  {who}  {text}")
        if show_bytes:
            print(f"{'':20}{len(raw)} bytes in {(end - start) * 1000:.2f} ms: {raw.hex(' ')}")
    print(f"{good} good frames, {len(found) - good} broken")
    return good, len(found) - good


def type_into_a(expr, port=None):
    ports = [port] if port else glob.glob("/dev/serial/by-id/*expr-link_board_A_*")
    if len(ports) != 1:
        raise SystemExit("board A isn't on USB. Plug it in, or use --manual 10 and type on it another way.")
    fd = os.open(ports[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        t = termios.tcgetattr(fd)
        t[0] = t[1] = t[3] = 0
        t[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        termios.tcsetattr(fd, termios.TCSANOW, t)
        os.write(fd, expr.encode() + b"\r")
        time.sleep(1.5)
        try:
            return os.read(fd, 4096).decode("ascii", "replace")
        except BlockingIOError:
            return ""
    finally:
        os.close(fd)


def record(path, seconds, expr, port):
    base = ["sigrok-cli", "-d", "fx2lafw"]
    try:
        # The first scan after plugging in loads the analyser's firmware, which takes a moment
        for _ in range(3):
            seen = subprocess.run(base + ["--scan"], capture_output=True, text=True).stdout
            if "fx2lafw" in seen:
                break
            time.sleep(1)
        else:
            raise SystemExit("no logic analyser found. Is it plugged in?")
        p = subprocess.Popen(base + ["--channels", "D0=A_to_B,D1=B_to_A", "--config", f"samplerate={RATE}",
                                     "--time", str(int(seconds * 1000)), "-o", path])
    except FileNotFoundError:
        raise SystemExit("sigrok-cli isn't installed: sudo apt install sigrok-cli pulseview")
    try:
        if expr is None:
            print(f"recording for {seconds:g} s, type into board A now")
        else:
            time.sleep(1.5)
            if "=" not in (said := type_into_a(expr, port)) and "error" not in said:
                print(f"board A didn't answer: {said!r}")
        if p.wait(timeout=seconds + 15):
            raise SystemExit("sigrok-cli couldn't record")
    finally:
        if p.poll() is None:
            p.kill()


def main():
    ap = argparse.ArgumentParser(description="record and decode the link between the boards")
    ap.add_argument("--expr", default="-sqrt(2+4.25*8)")
    ap.add_argument("--manual", type=float, metavar="SECONDS")
    ap.add_argument("--read", metavar="FILE")
    ap.add_argument("--out", default="build/link.sr")
    ap.add_argument("--a", help="board A's port, if it isn't a Pico")
    args = ap.parse_args()
    path = args.read or args.out
    if not args.read:
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        record(path, args.manual or 4, None if args.manual else args.expr, args.a)
        print(f"saved {path}")
    good, broken = report(path)
    sys.exit(0 if good and not broken else 1)


if __name__ == "__main__":
    main()
