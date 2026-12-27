#!/usr/bin/env python3
"""Check that trains, road vehicles and ships find very long routes on an 8192x8192 map.

The ground comes from a heightmap this script writes: flat land with a sea across the south, which two
land walls make a ship zigzag through. A scripted company (fork/tools/longroute_ai) builds a train line and
a road line with a side line every 64 tiles, and two docks, and sends one vehicle on each. The check wants
the train and the road vehicle to arrive and the ship to get half of its way, none of them reported lost.
The settings of the pathfinder keep their defaults; the most nodes any search closed is reported.

Usage: fork/tools/longroute.py [--bin BIN] [--baseset DIR] [--broken] [--days N]
--broken cuts all three routes: the check then wants each vehicle reported lost, which shows that a lost
vehicle would be seen. A full run lasts five game years, some 6 minutes on an idle computer; --broken half a
minute. Exit status 1 if the check fails.
"""
import argparse
import pathlib
import re
import struct
import sys
import time
import zlib

sys.dont_write_bytecode = True  # importing bench must not leave files in fork/tools
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bench

AI = pathlib.Path(__file__).resolve().parent / "longroute_ai"
SIZE = 8192
# The sea and its walls, in heightmap corners; longroute_ai/main.nut puts its docks on these coasts.
SEA_X = (32, 8160)
SEA_Y = (5000, 6000)
WALLS = ((2700, 5000, 5900), (5400, 5100, 6000))  # x, first y, last y
CUT = (4000, *SEA_Y)  # the wall of --broken
WALL_WIDTH = 10
VEHICLES = ("train", "road", "ship")
KINDS = {"t": "rail", "r": "road", "w": "ship", "^": "water regions"}


def heightmap(path, walls):
    """An 8-bit grey PNG, 0 for sea and 1 for land. With clockwise rotation a row of it is one x of the map."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    packer = zlib.compressobj(6)
    packed = []
    for x in range(SIZE):
        row = bytearray([1]) * SIZE
        if SEA_X[0] <= x <= SEA_X[1]:
            row[SEA_Y[0]:SEA_Y[1] + 1] = bytes(SEA_Y[1] + 1 - SEA_Y[0])
            for wall_x, first, last in walls:
                if wall_x <= x < wall_x + WALL_WIDTH:
                    row[first:last + 1] = bytes([1]) * (last + 1 - first)
        packed.append(packer.compress(b"\0" + bytes(row)))
    packed.append(packer.flush())
    header = struct.pack(">IIBBBBB", SIZE, SIZE, 8, 0, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", b"".join(packed)) + chunk(b"IEND", b""))


def play(a):
    walls = WALLS + ((CUT,) if a.broken else ())
    ground = bench.WORK / ("longroute-broken.png" if a.broken else "longroute.png")
    heightmap(ground, walls)
    script = ["script mark.log", "echo started", f"start_ai LongRoute broken={int(a.broken)}", "script"]
    run = bench.make_dir("longroute-broken" if a.broken else "longroute", SIZE, {
        "game_creation.heightmap_rotation": 1, "game_creation.starting_year": 2050,
        "game_creation.amount_of_rivers": 0, "game_creation.custom_town_number": 1,
        "difficulty.number_towns": 4, "difficulty.industry_density": 0,
        "game_creation.tree_placer": 0, "construction.extra_tree_placement": 0,
    }, script=script)
    (run / "scripts/game_start.scr").write_text(
        "\n".join(["setting difficulty.infinite_money true", "setting difficulty.vehicle_breakdowns 0", *script]) + "\n")
    (run / "ai").mkdir()
    (run / "ai/longroute").symlink_to(AI)

    seen, lost, arrived, closed, failed = 0, set(), set(), {}, []
    with bench.game(a.bin, run, ["-g", str(ground), "-G", str(bench.SEED), "-v", f"null:ticks={a.days * 74}",
                                 "-d", "script=4,yapf=3"]) as g:
        while True:
            over = g.end is not None
            lines, seen = g.lines[seen:], len(g.lines)
            for when, text in lines:
                if hit := re.search(r"\[YAPF(.)\](.).* (\d+) closed", text):
                    most = closed.get(hit[1], (0, 0, 0))
                    closed[hit[1]] = (max(most[0], int(hit[3])), most[1] + 1, most[2] + (hit[2] == "!"))
                elif "LONGROUTE" in text:
                    print(f"{when - g.start:7.1f} s  {text[text.index('LONGROUTE'):]}", flush=True)
                    if hit := re.search(r"LONGROUTE LOST (\w+)", text):
                        lost.add(hit[1])
                    elif hit := re.search(r"LONGROUTE ARRIVED (\w+)", text):
                        arrived.add(hit[1])
                    elif "LONGROUTE FAILED" in text:
                        failed.append(text)
            done = lost >= set(VEHICLES) if a.broken else (arrived >= set(VEHICLES) or bool(lost))
            if over or done or failed:
                break
            time.sleep(1)
        status = g.status
    for kind, (most, searches, misses) in sorted(closed.items()):
        print(f"{KINDS.get(kind, kind)}: {searches} searches, {misses} without a path, at most {most} nodes closed")
    print(f"peak RSS {g.rss / bench.MIB:.0f} MiB, {g.end - g.start:.0f} s")

    if over and status != 0:
        return f"the game ended with status {status}, see {run}/stamped.log"
    if failed:
        return "the company could not build, see the lines above"
    if missing := {"t", "r", "^"} - closed.keys():  # read from debug lines of yapf_base.hpp
        return f"no search of {sorted(KINDS[kind] for kind in missing)} was logged"
    if a.broken:
        return None if lost >= set(VEHICLES) else f"not reported lost: {sorted(set(VEHICLES) - lost)}"
    if lost:
        return f"lost: {sorted(lost)}"
    return None if arrived >= set(VEHICLES) else f"not there after {a.days} days: {sorted(set(VEHICLES) - arrived)}"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--bin", type=pathlib.Path, default=bench.BUILD / "openttd")
    p.add_argument("--baseset", type=pathlib.Path, help="directory with OpenGFX")
    p.add_argument("--broken", action="store_true", help="cut the routes; every vehicle has to be reported lost")
    p.add_argument("--days", type=int, default=3000, help="give up after this many game days")
    a = p.parse_args()
    a.bin = a.bin.resolve()
    bench.BASESET = a.baseset or bench.BASESET
    bench.WORK.mkdir(exist_ok=True)
    if error := play(a):
        print(f"longroute FAILED: {error}")
        sys.exit(1)
    print("longroute OK")


if __name__ == "__main__":
    main()
