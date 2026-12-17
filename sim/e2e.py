#!/usr/bin/env python3
"""
e2e.py - end-to-end test of the real firmware on two simulated ATmega2560s.

Every expression is typed into board A's console exactly as a user would;
the printed answer is parsed and checked against the host build of the same
evaluator (tools/exprcli). Scenarios:

  clean     every vector on a perfect link: all must match
  noisy     same vectors with bit errors and byte loss: every answer must be
            correct or an explicit "no reply" error - never a wrong value
  outage    link cut for 800 ms: one reported failure, then recovery
  watchdog  board B hangs; its watchdog resets it; A reports the lost request
            and the next one succeeds
  limits    longest legal input, too-long input, deep nesting

Also collects measurements used in the design doc: evaluation time on the
target per expression, round-trip times, stack high-water marks, UART errors.

usage: e2e.py --sim build/twin_sim --fw firmware/build --cli build/exprcli
"""
import argparse
import re
import subprocess
import sys
import tempfile

VECTORS = [
    "-sqrt(2+4.25*8)",                     # the example from the task sheet
    "1+2*3", "(1+2)*3", "10-4-3", "100/10/5", "2^3^2", "-2^2", "(-2)^3",
    "2^10", "2^-3", "2^0.5", "--3", "-(-3)", "2*-3", " 7 ", "sqrt ( 9 )",
    "1/3", "2/3", "0.1+0.2", "pi", "e", "2*pi*6371", "123456789", "1e-5",
    "1.5e3*2.5e-2", "SQRT(16)", "abs(-7.25)", "sin(pi/6)", "cos(0)",
    "tan(0.5)", "ln(e^2)", "log(1000)", "exp(1)", "sqrt(2)*sqrt(2)",
    "((((((1+2)*3)-4)/5)^2)+6)", "3.4e38*1", "1e-50",
    # errors: message and caret position must match
    "1/0", "5 + 1/(3-3)", "sqrt(-1)", "ln(0)", "(-8)^(1/3)", "3e38*10",
    "2^200", "exp(100)", "", "2+", "*2", "2**3", "(2", "2)", "()",
    "sqrt 4", "foo(1)", "2(3)", "1e", "2 & 3", "1.2.3",
]

HEAVY = [  # for worst-case evaluation time on the target
    "sin(1)*cos(2)*tan(0.5)*exp(1.5)*ln(7)*log(9)*sqrt(11)*sin(3)*cos(4)*tan(0.1)*exp(0.2)*ln(8)*log(3)*sqrt(5)",
    "2^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5^0.5",
    "((((((((((((((((((((((((((((((((((((1+2)*3)/4)-5)*6)/7)+8)*9)/10)-11)*12)/13)+14)*15)))))))))))))))))))))",
]

LONGEST = "+".join(["1"] * 60)  # 119 chars
TOO_LONG = "1" * 121
DEEP = "(" * 41 + "1" + ")" * 41  # one level beyond the evaluator's stack


def expected(cli, exprs):
    out = subprocess.run([cli], input="\n".join(exprs) + "\n", capture_output=True, text=True,
                         check=True).stdout.splitlines()
    res = {}
    for e, line in zip(exprs, out):
        p = line.split(" ", 3)
        if p[0] == "OK":
            res[e] = ("ok", p[2], None)
        else:
            res[e] = ("err", p[3], int(p[2]))
    return res


def run(args, lines, extra=()):
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
        f.write("\n".join(lines) + "\n")
        path = f.name
    cmd = [args.sim, "--a", f"{args.fw}/commander.elf", "--b", f"{args.fw}/evaluator.elf",
           "--script", path, "--max-sim", "600", *extra]
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        print(p.stdout[-3000:], p.stderr[-2000:])
        raise SystemExit(f"simulator exited with {p.returncode}")
    warnings = [l for l in p.stderr.splitlines() if "overrun" in l.lower()]
    if warnings:
        raise SystemExit("simulator reported UART overruns:\n" + "\n".join(warnings[:5]))
    return p.stdout, p.stderr


def parse_a(log):
    """Group A's console lines by the expression typed at the prompt."""
    items, cur = [], None
    for line in log.splitlines():
        if not line.startswith("A| "):
            continue
        body = line[3:]
        if body.startswith("> "):
            cur = {"input": body[2:], "lines": []}
            items.append(cur)
        elif cur is not None:
            cur["lines"].append(body)
    for it in items:
        it["value"] = it["error"] = it["caret"] = None
        it["link_fail"] = False
        it["sends"] = 1
        for l in it["lines"]:
            m = re.search(r"\[seq \d+, (\d+) sends?, rtt (\d+) ms(?:, eval (\d+) us)?\]", l)
            if m:
                it["sends"], it["rtt"] = int(m.group(1)), int(m.group(2))
                if m.group(3):
                    it["eval_us"] = int(m.group(3))
                l = l[:m.start()].rstrip()
            if l.startswith("= "):
                it["value"] = l[2:].split()[0]
            elif l.strip() == "^":
                # caret column on screen, minus the "> " prompt and trimmed spaces
                lead = len(it["input"]) - len(it["input"].lstrip(" "))
                it["caret"] = l.index("^") - 2 - lead
            elif l.startswith("error: no reply"):
                it["link_fail"] = True
            elif l.startswith("error: "):
                it["error"] = l[7:].split("   (retransmitted")[0]
            m = re.search(r"retransmitted (\d+) time", l)
            if m:
                it["sends"] = 1 + int(m.group(1))
    return items


def eval_times(log):
    return [int(m.group(1)) for m in re.finditer(r"^B\| \[seq \d+\] .*\((\d+) us\)$", log, re.M)]


class Checker:
    def __init__(self):
        self.failures = 0
        self.lines = []

    def fail(self, msg):
        self.failures += 1
        print("  FAIL", msg)

    def check_answers(self, items, exp, allow_link_fail):
        ok = close = link_fail = 0
        for it in items:
            e = it["input"] if it["input"] in exp else it["input"].strip()
            if e not in exp:
                continue
            kind, text, pos = exp[e]
            if it["link_fail"]:
                if allow_link_fail:
                    link_fail += 1
                    continue
                self.fail(f"{e!r}: unexpected link failure")
                continue
            if kind == "ok":
                if it["value"] == text:
                    ok += 1
                elif it["value"] is not None and abs(float(it["value"]) - float(text)) <= 2e-6 * max(1.0, abs(float(text))):
                    close += 1  # last-digit libm difference, reported separately
                    print(f"  note: {e!r} board={it['value']} host={text} (libm last-digit)")
                else:
                    self.fail(f"{e!r}: board printed {it['value']!r} / error {it['error']!r}, expected {text}")
            else:
                if e == "":
                    ok += 1  # empty line just reprints the prompt
                elif it["error"] == text and it["caret"] == pos:
                    ok += 1
                else:
                    self.fail(f"{e!r}: board error {it['error']!r} at {it['caret']}, expected {text!r} at {pos}")
        return ok, close, link_fail


def stat(log, board, label):
    """First number after `label` on one of `board`'s console lines (last match wins)."""
    found = re.findall(rf"^{board}\|.*?{re.escape(label)}\D*?(\d+)", log, re.M)
    return int(found[-1]) if found else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim", required=True)
    ap.add_argument("--fw", required=True)
    ap.add_argument("--cli", required=True)
    ap.add_argument("--log", help="write the clean-run console log here")
    args = ap.parse_args()

    exp = expected(args.cli, VECTORS + HEAVY + [LONGEST, DEEP])
    c = Checker()

    # ---------------------------------------------------------------- clean
    print("[clean link]")
    log, summary = run(args, ["verbose"] + VECTORS + HEAVY + [LONGEST, TOO_LONG, DEEP, "stats", "!b stats"])
    if args.log:
        open(args.log, "w").write(log)
    items = parse_a(log)
    ok, close, _ = c.check_answers(items, exp, allow_link_fail=False)
    n = sum(1 for it in items if it["input"] in exp or it["input"].strip() in exp)
    print(f"  {ok} exact, {close} within 2e-6 (libm), of {n} expressions")
    too_long = [it for it in items if it["input"] == TOO_LONG]
    if not too_long or not any("too long" in l for l in too_long[0]["lines"]):
        c.fail("121-char input was not rejected locally by A")
    if any(it["sends"] != 1 for it in items if it["input"] in exp or it["input"].strip() in exp):
        c.fail("retransmission on a clean link")
    t = eval_times(log)
    rtts = [it["rtt"] for it in items if "rtt" in it]
    heavy_t = [it.get("eval_us") for it in items if it["input"] in HEAVY]
    print(f"  board B eval time: median {sorted(t)[len(t) // 2]} us, max {max(t)} us "
          f"(heavy cases: {heavy_t})")
    print(f"  round trip A->B->A: min {min(rtts)} ms, max {max(rtts)} ms "
          f"(longest input: {next(it['rtt'] for it in items if it['input'] == LONGEST)} ms)")
    for board, label in (("A", "stack unused (B)"), ("B", "stack never used"),
                         ("A", "uart overruns"), ("B", "overruns"), ("B", "rx dropped")):
        print(f"  {board} {label}: {stat(log, board, label)}")
    if stat(log, "B", "overruns") != 0 or stat(log, "A", "uart overruns") != 0:
        c.fail("UART overruns on a clean link")
    print("  " + summary.strip().splitlines()[0])

    # ---------------------------------------------------------------- noisy
    for ber, drop, seed in ((1e-3, 0.005, 7), (3e-3, 0.02, 11)):
        print(f"[noisy link: BER {ber}, byte loss {drop}]")
        log, summary = run(args, ["verbose"] + VECTORS + HEAVY + ["stats"],
                           ("--ber", str(ber), "--drop", str(drop), "--seed", str(seed)))
        items = parse_a(log)
        ok, close, lf = c.check_answers(items, exp, allow_link_fail=True)
        retx = stat(log, "A", "retransmits")
        print(f"  {ok + close} correct, {lf} reported link failures, 0 wrong allowed | "
              f"A: {retx} retransmits, crc err {stat(log, 'A', 'crc errors')}, "
              f"len err {stat(log, 'A', 'length errors')}")
        print("  " + " | ".join(summary.strip().splitlines()[1:3]))

    # ---------------------------------------------------------------- outage
    print("[link outage 800 ms]")
    log, _ = run(args, ["1+1", "!outage 800", "2+2", "3+3", "stats"])
    items = parse_a(log)
    by = {it["input"]: it for it in items}
    if not by["2+2"]["link_fail"]:
        c.fail("request during outage was not reported as failed")
    if by["3+3"]["value"] != "6.0":
        c.fail("no recovery after outage")
    print(f"  during outage: {'reported failure' if by['2+2']['link_fail'] else by['2+2']}; "
          f"after: {by['3+3']['value']}")

    # ---------------------------------------------------------------- watchdog
    print("[board B hangs -> watchdog reset]")
    log, _ = run(args, ["1+1", "!b hang", "3*3", "4*4"])
    items = parse_a(log)
    by = {it["input"]: it for it in items}
    rebooted = "reset: watchdog" in log
    if not rebooted:
        c.fail("B did not report a watchdog reset")
    if not (by["3*3"]["link_fail"] or by["3*3"]["value"] == "9.0"):
        c.fail(f"request during B reset neither failed cleanly nor succeeded: {by['3*3']}")
    if by["4*4"]["value"] != "16.0":
        c.fail("no recovery after B reset")
    print(f"  B reset cause logged: {rebooted}; request during reset: "
          f"{'reported failure' if by['3*3']['link_fail'] else by['3*3']['value']}; "
          f"next request: {by['4*4']['value']}")

    print(f"e2e          {c.failures} failures")
    sys.exit(1 if c.failures else 0)


if __name__ == "__main__":
    main()
