#!/usr/bin/env python3
"""Tables for the evidence file from results.jsonl: "median (min-max, n)". Usage: tables.py [results.jsonl]"""
import collections
import json
import pathlib
import statistics
import sys

path = sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[2] / "build-bench/results.jsonl"
rows = [json.loads(x) for x in open(path)]


def cell(rs, get):
    v = [x for r in rs if (x := get(r) if callable(get) else r.get(get)) is not None]
    if not v:
        return "-"
    return f"{statistics.median(v):.3g}" + (f" ({min(v):.3g}-{max(v):.3g}, n={len(v)})" if len(v) > 1 else " (single)")


def table(kind, keys, columns):
    groups = collections.defaultdict(list)
    for r in rows:
        if r["kind"] == kind:
            groups[tuple(str(r.get(k, "")) for k in keys)].append(r)
    if not groups:
        return
    print(f"\n### {kind}\n\n| {' | '.join([*keys, *columns])} |\n|{'---|' * (len(keys) + len(columns))}")
    for key, rs in groups.items():
        print(f"| {' | '.join([*key, *(cell(rs, g) for g in columns.values())])} |")


def step(name):
    return lambda r: next((t for k, t in r["timeline"].items() if k.startswith(name)), None)


def between(a, b):
    return lambda r: None if step(a)(r) is None or step(b)(r) is None else step(b)(r) - step(a)(r)


def same(*names):
    return {n: n for n in names}


table("gen", ["size", "bin"], same("gen_s", "peak_rss_mib"))
table("sim", ["size", "bin", "save"], same("ticks_per_s", "ms_per_tick", "peak_rss_mib", "loop_median_ms", "loop_p99_ms",
                                           "loop_max_ms", "loops_over_27ms"))
table("save", ["size", "bin", "save", "format"], same("size_mib", "dump_s", "compress_write_s", "load_s", "load_after_s",
                                                      "save_peak_rss_mib", "load_peak_rss_mib"))
table("join", ["size", "bin", "save", "format", "settings", "rate_mbit", "way", "pause_on_join", "save_first"],
      {"joined": lambda r: int(r["joined"] and r["still_connected_after_hold"]),
       "dump": between("server starts dump", "server ends dump"),
       "dump end to last packet queued": between("server ends dump", "server queued last packet"),
       "to last packet received": between("server ends dump", "last map packet"),
       "client load": between("last map packet", "client loaded"),
       "loaded to active": between("client loaded", "client active"),
       "drop after dump end": between("server ends dump", "server drops"), "total to active": step("client active"),
       "longest silence": "longest_silence_s", "map MiB": "map_mib",
       "server MiB": "server_peak_rss_mib", "client MiB": "client_peak_rss_mib"})
drops = collections.Counter((r["size"], r.get("settings", "default"), r["rate_mbit"], r["format"], r["pause_on_join"], k.split(": ", 1)[1])
                            for r in rows if r["kind"] == "join" for k in r["timeline"] if "drops" in k or "error" in k)
for k, n in drops.items():
    print(n, *k)
for r in rows:
    if r["kind"] == "prof":
        print(json.dumps({k: r[k] for k in r if k not in ("kind", "time")}))
