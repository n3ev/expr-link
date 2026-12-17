#!/usr/bin/env python3
"""
oracle.py - check the board's evaluator and formatter against Python.

1. Expressions: random well-conditioned expressions are evaluated by the C
   evaluator (via exprcli, float32) and by Python's own parser (float64).
   This is a third, completely independent implementation of precedence,
   associativity and unary minus. Values must agree to within float32
   accuracy scaled by the largest intermediate magnitude; errors must agree
   in kind.

2. Formatter: random float32 bit patterns are formatted by C and by an exact
   Decimal reference (7 significant digits, round half up). Must match
   character for character.

usage: oracle.py path/to/exprcli [iterations]
"""
import math
import random
import struct
import subprocess
import sys
from decimal import ROUND_HALF_UP, Decimal, getcontext

STATUS = {0: "OK", 8: "DIV_ZERO", 9: "DOMAIN", 10: "OVERFLOW"}


def f32(x):
    """Round a Python float to the nearest float32."""
    return struct.unpack("<f", struct.pack("<f", x))[0]


EPS = 2.0 ** -24  # float32 unit roundoff


class Gen:
    """Builds (our_syntax, python_syntax, value, err) tuples.

    `err` is a first-order forward error bound for evaluating the expression
    in float32 (each operation adds half an ulp, and propagates its inputs'
    error through its derivative). Python evaluates in float64 with its own
    parser; the C result must land within a small multiple of `err`.
    Sub-expressions whose sign or domain float32 cannot decide reliably
    (e.g. sqrt of something within its own error bound of zero) are rejected
    and regenerated.
    """

    NS = {
        "sqrt": math.sqrt, "abs": abs, "sin": math.sin, "cos": math.cos,
        "tan": math.tan, "ln": math.log, "log10": math.log10, "exp": math.exp,
        "pi": math.pi, "e": math.e,
    }

    def __init__(self, rng):
        self.r = rng

    def value(self, py):
        return eval(py, {"__builtins__": {}}, self.NS)

    def literal(self):
        r = self.r
        k = r.randrange(5)
        if k == 0:
            s = str(r.randrange(1, 100))
        elif k == 1:
            s = f"{r.randrange(0, 100)}.{r.randrange(1, 1000)}"
        elif k == 2:
            s = f".{r.randrange(1, 100)}"
        elif k == 3:
            s = f"{r.randrange(1, 10)}.{r.randrange(0, 100)}e{r.choice(['', '+', '-'])}{r.randrange(0, 6)}"
        else:
            s = r.choice(["pi", "e"])
        v = self.value(s)
        return s, s, v, abs(v) * EPS

    def node(self, depth):
        r = self.r
        if depth <= 0:
            return self.literal()
        k = r.randrange(10)
        if k < 2:
            return self.literal()
        if k == 2:
            a = self.node(depth - 1)
            return f"({a[0]})", f"({a[1]})", a[2], a[3]
        if k == 3:
            a = self.node(depth - 1)
            return f"-({a[0]})", f"-({a[1]})", -a[2], a[3]
        if k == 4:
            return self.func(depth)
        return self.binary(depth)

    def func(self, depth):
        r = self.r
        for _ in range(10):
            a = self.node(depth - 1)
            name = r.choice(["sqrt", "abs", "sin", "cos", "tan", "ln", "log", "exp"])
            x, ex = a[2], a[3]
            if name in ("sqrt", "ln", "log") and x <= 10 * ex + 1e-30:
                continue  # float32 might see this as <= 0
            if name in ("sin", "cos", "tan") and abs(x) > 50:
                continue
            if name == "tan" and abs(math.cos(x)) < 0.2:
                continue
            if name == "exp" and abs(x) > 20:
                continue
            pyname = "log10" if name == "log" else name
            py = f"{pyname}({a[1]})"
            v = self.value(py)
            deriv = {
                "sqrt": lambda: 0.5 / math.sqrt(x),
                "abs": lambda: 1.0,
                "sin": lambda: 1.0,
                "cos": lambda: 1.0,
                "tan": lambda: 1.0 / math.cos(x) ** 2,
                "ln": lambda: 1.0 / x,
                "log": lambda: 1.0 / (x * math.log(10)),
                "exp": lambda: math.exp(x),
            }[name]()
            err = abs(deriv) * ex + 2 * abs(v) * EPS  # libm: allow 1 ulp
            return f"{name}({a[0]})", py, v, err
        return self.literal()

    def binary(self, depth):
        r = self.r
        for _ in range(10):
            a, b = self.node(depth - 1), self.node(depth - 1)
            op = r.choice("+-*/^")
            x, ex, y, ey = a[2], a[3], b[2], b[3]
            if op == "/" and abs(y) <= 10 * ey + 1e-30:
                continue  # divisor indistinguishable from zero in float32
            if op == "^" and (not (0.1 < x < 20) or abs(y) > 4 or x <= 10 * ex):
                continue  # keep powers tame and the base clearly positive
            ours = f"({a[0]}){op}({b[0]})"
            py = f"({a[1]}){'**' if op == '^' else op}({b[1]})"
            v = self.value(py)
            if abs(v) > 1e15 or (v != 0 and abs(v) < 1e-15):
                continue  # stay far from float32 overflow/underflow
            if op in "+-":
                err = ex + ey
            elif op == "*":
                err = abs(y) * ex + abs(x) * ey
            elif op == "/":
                err = (ex + abs(v) * ey) / abs(y)
            else:
                err = abs(y * x ** (y - 1)) * ex + abs(math.log(x) * v) * ey + abs(v) * EPS
            return ours, py, v, err + abs(v) * EPS
        return self.literal()


def run_cli(cli, args, lines):
    out = subprocess.run([cli] + args, input="\n".join(lines) + "\n", capture_output=True,
                         text=True, check=True).stdout
    return out.splitlines()


def check_expressions(cli, n, rng):
    g = Gen(rng)
    cases = []
    while len(cases) < n:
        ours, py, v, mag = g.node(rng.randrange(1, 5))
        if len(ours) > 120:
            continue
        cases.append((ours, py, g.value(py), mag))  # final value from Python's own parser
        # (mag is the float32 error bound for this expression)

    # A few hand-picked cases whose Python answer is an error.
    for ours, err in [("1/0", "DIV_ZERO"), ("sqrt(-2)", "DOMAIN"), ("ln(0)", "DOMAIN"),
                      ("(-8)^(1/3)", "DOMAIN"), ("1e30*1e30", "OVERFLOW")]:
        cases.append((ours, None, err, 0))

    results = run_cli(cli, [], [c[0] for c in cases])
    assert len(results) == len(cases)

    bad = 0
    worst = 0.0
    for (ours, py, v, mag), res in zip(cases, results):
        parts = res.split()
        if py is None:  # expected error
            got = STATUS.get(int(parts[1]), parts[1]) if parts[0] == "ERR" else "OK"
            if got != v:
                bad += 1
                print(f"  MISMATCH {ours!r}: want {v}, got {res}")
            continue
        if parts[0] != "OK":
            bad += 1
            print(f"  MISMATCH {ours!r}: python={v!r}, C={res}")
            continue
        c = struct.unpack("<f", bytes.fromhex(parts[1])[::-1])[0]
        bound = mag
        ratio = abs(c - v) / (bound + 1e-300)
        worst = max(worst, ratio)
        if abs(c - v) > 4 * bound + 1e-30:
            bad += 1
            print(f"  MISMATCH {ours!r}: python={v!r} C={c!r} |diff|={abs(c - v):.3g} bound={bound:.3g}")
        if bad > 20:
            break
    print(f"  expressions: {len(cases)} checked against Python (float64), worst |C - Python| = "
          f"{worst:.2f} x its float32 error bound, {bad} mismatches")
    return bad


def ref_format(x):
    """Exact reference for core/numfmt.c."""
    if x == 0:
        return "0.0"
    if math.isinf(x):
        return "inf" if x > 0 else "-inf"
    if math.isnan(x):
        return "nan"
    sign = "-" if x < 0 else ""
    d = Decimal(abs(x))  # exact: every float32 is exactly a float64
    exp = d.adjusted()
    q = d.scaleb(-exp + 6).quantize(Decimal(1), rounding=ROUND_HALF_UP)
    if q >= 10 ** 7:
        q //= 10
        exp += 1
    digits = str(int(q))
    assert len(digits) == 7
    sig = digits.rstrip("0") or "0"
    if -4 <= exp < 7:
        if exp >= 0:
            ip, fp = digits[: exp + 1], digits[exp + 1:].rstrip("0")
            return f"{sign}{ip}.{fp or '0'}"
        return f"{sign}0.{'0' * (-exp - 1)}{sig}"
    mant = sig[0] + "." + (sig[1:] or "0")
    return f"{sign}{mant}e{'-' if exp < 0 else '+'}{abs(exp):02d}"


def check_format(cli, n, rng):
    getcontext().prec = 200
    bits = [rng.getrandbits(32) for _ in range(n)]
    # values right at rounding and power-of-ten boundaries
    for k in range(-45, 39):
        for t in (1.0, 9.9999995, 9.999999, 1.0000005, 5.0000005):
            try:
                v = f32(t * 10.0 ** k)
            except OverflowError:
                continue
            b = struct.unpack("<I", struct.pack("<f", v))[0]
            bits += [b, b + 1, max(b - 1, 0), b | 0x80000000]
    bits += [0x00000001, 0x007FFFFF, 0x00800000, 0x7F7FFFFF, 0x80000000, 0x3EAAAAAB]
    bits = [b for b in bits if (b >> 23) & 0xFF != 0xFF]  # skip inf/nan payloads
    got = run_cli(cli, ["--fmt"], [f"{b:08x}" for b in bits])
    bad = 0
    for b, g in zip(bits, got):
        x = struct.unpack("<f", struct.pack("<I", b))[0]
        want = ref_format(x)
        if g != want:
            bad += 1
            if bad <= 10:
                print(f"  FORMAT {b:08x} ({x!r}): C={g!r} want={want!r}")
    print(f"  formatter: {len(bits)} float32 values checked exactly, {bad} mismatches")
    return bad


def main():
    cli = sys.argv[1]
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 5000
    rng = random.Random(61)
    bad = check_expressions(cli, n, rng)
    bad += check_format(cli, n * 10, rng)
    print(f"oracle       {'0 failures' if not bad else f'{bad} FAILURES'}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
