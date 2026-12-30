#!/usr/bin/env python3
"""
hwtest.py - runs the end-to-end checks on two real boards over USB.

Types the same expressions as sim/e2e.py into board A and compares every answer
with the host build, then soaks the link, then hangs board B and checks that its
watchdog brings it back. Needs nothing but Python and the two USB cables.

usage: hwtest.py --cli build/exprcli [--a PORT] [--b PORT] [--soak N] [--log FILE]

Pico boards are found by their USB name, so --a and --b are only for other boards.
"""
import argparse
import glob
import os
import random
import re
import select
import sys
import termios
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sim"))
from e2e import DEEP, HEAVY, LONGEST, TOO_LONG, VECTORS, Checker, eval_times, expected, parse_a, stat  # noqa: E402


class Board:
    def __init__(self, name, port):
        self.name, self.port, self.text, self.fd = name, port, "", None
        self.open()

    def open(self, wait=10):
        end = time.time() + wait
        while True:
            try:
                self.fd = os.open(self.port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
                break
            except OSError as e:
                if time.time() > end:
                    raise SystemExit(f"can't open board {self.name} at {self.port}: {e.strerror}")
                time.sleep(0.1)
        t = termios.tcgetattr(self.fd)
        t[0] = t[1] = t[3] = 0
        t[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        t[4] = t[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, t)

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

    def read(self, wait):
        """whatever arrives within `wait` seconds. None if the port went away"""
        if not select.select([self.fd], [], [], wait)[0]:
            return ""
        try:
            got = os.read(self.fd, 4096)
        except OSError:
            return None
        if not got:
            return None
        got = got.decode("ascii", "replace")
        self.text += got
        return got

    def drain(self, quiet=0.3):
        while self.read(quiet):
            pass

    def send(self, s):
        os.write(self.fd, s.encode())

    def ask(self, line, wait=5):
        """type a line at the prompt and wait for the next prompt"""
        start = len(self.text)
        self.send(line + "\r")
        end = time.time() + wait
        while time.time() < end:
            if self.read(0.05) is None:
                raise SystemExit(f"board {self.name} disappeared from USB")
            if self.text[start:].endswith("\n> "):
                return self.text[start:]
        raise SystemExit(f"board {self.name} gave no prompt back after {line!r}, last output: {self.text[-200:]!r}")

    def log(self):
        return "\n".join(f"{self.name}| {l}" for l in self.text.replace("\r", "").split("\n"))


def find(which):
    hits = glob.glob(f"/dev/serial/by-id/*expr-link_board_{which}_*")
    if len(hits) != 1:
        raise SystemExit(f"found {len(hits)} boards running the board {which} firmware, need 1. "
                         "Is it flashed and plugged in with a data cable?")
    return hits[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cli", required=True)
    ap.add_argument("--a")
    ap.add_argument("--b")
    ap.add_argument("--soak", type=int, default=1000, help="random requests in the soak (default 1000)")
    ap.add_argument("--log", help="write both consoles here")
    args = ap.parse_args()

    b = Board("B", args.b or find("B"))
    a = Board("A", args.a or find("A"))
    c = Checker()
    a.drain()
    b.drain()

    a.ask("")  # clears anything half typed
    if "evaluator online" not in a.ask("ping"):
        raise SystemExit("A can't reach B. Check the three wires: A6 to B7, A7 to B6, A8 to B8 (GND).")
    if "verbose off" in a.ask("verbose"):
        a.ask("verbose")

    print("[expressions]")
    a.text = b.text = ""
    a.text = "> "
    exprs = VECTORS + HEAVY + [LONGEST, DEEP]
    exp = expected(args.cli, exprs)
    for e in VECTORS + HEAVY + [LONGEST, TOO_LONG, DEEP]:
        a.ask(e)
    a.ask("stats")
    b.drain()
    items = parse_a(a.log())[:-1]  # the last one is just the waiting prompt
    ok, close, _ = c.check_answers(items, exp, allow_link_fail=False)
    print(f"  {ok} exact, {close} within 2e-6 (libm), of {len(exprs)} expressions")
    too_long = [it for it in items if it["input"].startswith("1" * 100)]
    if not too_long or not any("too long" in l for l in too_long[0]["lines"]):
        c.fail("121-char input was not rejected by A")
    if any(it["sends"] != 1 for it in items):
        c.fail("something had to be sent twice on a clean link")
    t = sorted(eval_times(b.log()))
    rtts = [it["rtt"] for it in items if "rtt" in it]
    if not t or not rtts:
        raise SystemExit("no timings came back")
    print(f"  board B eval time: median {t[len(t) // 2]} us, max {max(t)} us")
    print(f"  round trip: {min(rtts)} to {max(rtts)} ms")
    b.send("stats\r")
    b.drain()
    screens = [(n, re.findall(r"^screen [ .]*(connected|not found)", x.text.replace("\r", ""), re.M)) for n, x in (("A", a), ("B", b))]
    if all(s for _, s in screens):
        print("  screens: " + ", ".join(f"{n} {s[-1]}" for n, s in screens))
        now = re.findall(r"^screen current (.*)", b.text.replace("\r", ""), re.M)
        print("  current sensor on B: " + (now[-1] if now else "not found"))

    print(f"[soak: {args.soak} random requests]")
    r = random.Random(1)
    sums = [f"{r.uniform(-999, 999):.3f}{r.choice('+-*/')}{r.uniform(1, 999):.3f}" for _ in range(args.soak)]
    sums = list(dict.fromkeys(sums))
    a.text = "> "
    for e in sums:
        a.ask(e)
    ok, close, _ = c.check_answers(parse_a(a.log())[:-1], expected(args.cli, sums), allow_link_fail=False)
    soak_log = a.log()
    a.text = "> "
    a.ask("stats")
    log = a.log()
    bad = {k: stat(log, "A", k) for k in ("failed", "retransmits", "crc errors", "uart framing err", "uart overruns")}
    print(f"  {ok + close} of {len(sums)} correct | since power-on: " + ", ".join(f"{v} {k}" for k, v in bad.items()))

    print("[board B hangs -> watchdog reset]")
    b.text = ""
    b.send("hang\r")
    b.drain(0.2)
    during = a.ask("3*3")
    b.close()
    time.sleep(1.5)
    b.open()
    b.drain(1.5)
    after = a.ask("4*4")
    if "reset: watchdog" not in b.text:
        c.fail(f"B did not report a watchdog reset: {b.text[-200:]!r}")
    if "no reply" not in during and "= 9.0" not in during:
        c.fail(f"request during the reset: {during!r}")
    if "= 16.0" not in after:
        c.fail(f"no recovery after the reset: {after!r}")
    print(f"  during: {'reported failure' if 'no reply' in during else 'answered'}; after: "
          f"{'answered' if '= 16.0' in after else 'no answer'}; B says: "
          + (re.findall(r"reset: .*", b.text) or ["nothing"])[-1].strip())

    if args.log:
        with open(args.log, "w") as f:
            f.write(soak_log + "\n" + a.log() + "\n" + b.log() + "\n")
    print(f"hwtest       {c.failures} failures")
    sys.exit(1 if c.failures else 0)


if __name__ == "__main__":
    main()
