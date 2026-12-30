#!/usr/bin/env python3
"""
test_linkcap.py - draws the firmware's own frames as a logic analyser recording
and checks that tools/linkcap.py reads them back.

usage: test_linkcap.py build/exprcli [--keep FILE]
"""
import contextlib
import io
import os
import random
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import linkcap  # noqa: E402

RATE = linkcap.RATE
EXPRS = ["-sqrt(2+4.25*8)", "1/3", "1/0", "2+", "(" * 8 + "1" + ")" * 8, "9" * 38, "1+" * 59 + "1"]


def wave(frames, baud, seconds, jitter):
    """one channel as a list of 0/1 samples: [(start time, bytes)] -> samples"""
    line = bytearray(b"\1") * int(seconds * RATE)
    for start, data in frames:
        for k, byte in enumerate(data):
            for i, bit in enumerate([0] + [byte >> b & 1 for b in range(8)] + [1]):
                a = start + (k * 10 + i) / baud
                lo, hi = (int(t * RATE + jitter.random()) for t in (a, a + 1 / baud))
                line[lo:hi] = bytes([bit]) * (hi - lo)
    return line


def save(path, a, b, chunk=700_000):
    data = bytes(x | y << 1 for x, y in zip(a, b))
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("version", "2")
        z.writestr("metadata", "[global]\nsigrok version=0.5.2\n\n[device 1]\ncapturefile=logic-1\n"
                               "total probes=8\nsamplerate=1 MHz\ntotal analog=0\n"
                               "probe1=A_to_B\nprobe2=B_to_A\nunitsize=1\n")
        for i in range(0, len(data), chunk):
            z.writestr(f"logic-1-{i // chunk + 1}", data[i:i + chunk])


def read(path):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        n = linkcap.report(path)
    return n, out.getvalue()


def main():
    cli = sys.argv[1]
    text = subprocess.run([cli, "--wire"], input="\n".join(EXPRS) + "\n", capture_output=True, text=True, check=True).stdout
    pairs = [[bytes.fromhex(h) for h in l.split()] for l in text.splitlines()]
    r, checks, failures = random.Random(1), 0, 0

    def check(ok, what):
        nonlocal checks, failures
        checks += 1
        if not ok:
            failures += 1
            print("FAIL", what)

    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "link.sr")
        # exact baud, then as far out as a UART still has to accept
        for baud in (38400, 38400 * 1.03, 38400 * 0.97):
            a, b, t = [], [], 0.01
            for req, rsp in pairs:
                a.append((t, req))
                t += len(req) * 10 / baud + 0.0005
                b.append((t, rsp))
                t += len(rsp) * 10 / baud + 0.01
            save(path, wave(a, baud, t, r), wave(b, baud, t, r))
            n, out = read(path)
            check(n == (2 * len(EXPRS), 0), f"{baud:.0f} baud: {n}\n{out}")
            for e in EXPRS:
                check(f"  {e}\n" in out, f"{e} missing at {baud:.0f} baud")
            for want in ("= -6.0 ", "= 0.3333333 ", "error at 2: division by zero", "(worked out in 348 us)"):
                check(want in out, f"{want!r} missing at {baud:.0f} baud\n{out}")
            if baud == 38400 and "--keep" in sys.argv:
                with open(path, "rb") as f, open(sys.argv[sys.argv.index("--keep") + 1], "wb") as g:
                    g.write(f.read())

        # any single flipped bit inside a frame must be reported as broken
        req = pairs[0][0]
        for _ in range(60):
            bad = bytearray(req)
            i = r.randrange(1, len(req) - 1)
            bad[i] ^= 1 << r.randrange(8)
            save(path, wave([(0.001, bad)], 38400, 0.02, r), b"\1" * int(0.02 * RATE))
            n, out = read(path)
            check(n[0] == 0 and n[1] >= 1, f"flipped bit in byte {i}: {n}\n{out}")

        save(path, b"\1" * 20000, b"\0" * 20000)
        n, out = read(path)
        check(n == (0, 0) and "CH1 reads 0" in out, f"dead wire: {out}")

    print(f"test_linkcap {checks} checks, {failures} failures")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
