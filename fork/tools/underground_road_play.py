#!/usr/bin/env python3
"""A game saved with roads and ramps underground, loaded and run by the real program.

The hidden test case "[.roadplay]" of src/tests/underground_road_play.cpp writes a game with a bus on each of three
streets that end at a mouth (rail, road, tram), with road and tramway underground. The program loads it anew for each
number of ticks and saves at the end; the same test case then reads those states: every bus before its mouth, every
one seen on the way back, the underground whole. No tram runs here: the game has none without an add-on, and the
test case beside the hidden one drives it.

Usage: fork/tools/underground_road_play.py [--bin build/openttd] [--test build/openttd_test]
The work directory is $OPENTTD_BENCH_WORK, as for bench.py. Exit status 1 if the check fails.
"""
import argparse
import os
import pathlib
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True  # importing bench must not leave files in fork/tools
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bench

# Apart enough to find each bus on each leg of its way; a street of seven tiles takes about a hundred ticks.
TICKS = (100, 200, 300, 400, 500, 600, 700, 800)


def hidden_case(test, **env):
    subprocess.run([str(test), "[.roadplay]"], cwd=test.parent, env={**os.environ, **env}, check=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--bin", type=pathlib.Path, default=bench.BUILD / "openttd")
    p.add_argument("--test", type=pathlib.Path, default=bench.BUILD / "openttd_test")
    a = p.parse_args()
    bench.WORK.mkdir(parents=True, exist_ok=True)
    save, states = bench.WORK / "roadplay.sav", bench.WORK / "roadplay-states"
    shutil.rmtree(states, ignore_errors=True)
    states.mkdir()
    hidden_case(a.test.resolve(), OTTD_ROADPLAY_SAVE=str(save))

    for ticks in TICKS:
        run = bench.make_dir("roadplay", "saved", {"gui.autosave_on_exit": "true", "misc.savegame_format": "none"},
                             script=bench.RUNNING)
        with bench.game(a.bin.resolve(), run, ["-g", str(save), "-v", f"null:ticks={ticks}", "-d", "desync=2"]) as g:
            g.finish(120)
            bench.check_running(g)
            bench.require(g.mark(), "end of loading", run)
            if g.find(r"(?i)assert|cache mismatch|broken"):
                sys.exit(f"the game reports a fault, see {run}/stamped.log")
        shutil.copy(run / "save/autosave/exit.sav", states / f"{ticks:04}.sav")
    hidden_case(a.test.resolve(), OTTD_ROADPLAY_STATES=str(states))
    print(f"underground_road_play: OK, {len(TICKS)} runs of up to {max(TICKS)} ticks")


if __name__ == "__main__":
    main()
