#!/usr/bin/env python3
"""Prove that the feedback terms of RunTileLoop (src/landscape.cpp) give the full period 2^n-1.

Reads the table from the source, so it checks what is compiled. Two independent methods:
algebra (the order of x modulo the characteristic polynomial) for every entry, and with
--walk also a step-by-step walk of the same recurrence as the C++ code (about 30 s for 26 bits).
Usage: fork/tools/lfsr_check.py [--walk]
"""
import pathlib
import re
import sys


def factors(m):
    found, d = [], 2
    while d * d <= m:
        if m % d == 0:
            found.append(d)
            while m % d == 0:
                m //= d
        d += 1
    return found + ([m] if m > 1 else [])


def maximal(feedback, n):
    """tile = (tile >> 1) ^ (-(tile & 1) & feedback) has the characteristic polynomial (feedback << 1) | 1."""
    poly = (feedback << 1) | 1
    if poly >> n != 1:
        return False

    def mul(a, b):
        r = 0
        while b:
            if b & 1:
                r ^= a
            b >>= 1
            a <<= 1
            if a >> n & 1:
                a ^= poly
        return r

    def power(e):
        r, base = 1, 2
        while e:
            if e & 1:
                r = mul(r, base)
            base = mul(base, base)
            e >>= 1
        return r

    period = (1 << n) - 1
    return power(period) == 1 and all(power(period // q) != 1 for q in factors(period))


def walk(feedback):
    tile, steps = 1, 0
    while True:
        tile = (tile >> 1) ^ feedback if tile & 1 else tile >> 1
        steps += 1
        if tile == 1:
            return steps


src = pathlib.Path(__file__).resolve().parents[2] / "src"
source = (src / "landscape.cpp").read_text()
low, high = (int(re.search(rf"{name} = (\d+)", (src / "map_type.h").read_text()).group(1))
             for name in ("MIN_MAP_SIZE_BITS", "MAX_MAP_SIZE_BITS"))
table = [int(v, 16) for v in re.search(r"feedbacks\[\] = \{(.*?)\}", source, re.S).group(1).split(",")]
ok = len(table) == 2 * (high - low) + 1
for n, feedback in enumerate(table, 2 * low):
    good = maximal(feedback, n)
    line = f"{n} bits {feedback:#x}: algebra {'full period' if good else 'NOT MAXIMAL'}"
    if "--walk" in sys.argv:
        steps = walk(feedback)
        good = good and steps == (1 << n) - 1
        line += f", walk {steps} steps, 2^{n}-1 = {(1 << n) - 1}"
    ok = ok and good
    print(line)
# Negative control: a wrong term must be rejected by both methods.
ok = ok and not maximal(0xD8E, 12) and walk(0xD8E) != 4095
print("OK" if ok else "FAILED")
sys.exit(not ok)
