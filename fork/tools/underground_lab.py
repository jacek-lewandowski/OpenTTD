#!/usr/bin/env python3
"""Measure what the underground costs: scratch builds with a route-search driver and a game-loop timer.

The C++ beside this script, in underground_lab/, is never part of the game. 'patch' adds it to a source tree with a
command 'lab' in the console, 'unpatch' takes it out again (git checkout of the three files it edits); build the tree
in between. The same patch applies to the tree at the end of the underground's first phase, which is the reference of
the surface measurements: its surface search is the unmodified game's.

  patch|unpatch TREE
  state    --bin B --save S --line LIST        a line underground with no ramp, built free: the state after --ticks
                                               and every search equal those of the game without it
  queries  --ref R --bin B --save S --pieces F the surface's queries: R with nothing underground against B with
           [--callgrind] [--content DIR]       nothing and with the pieces of F, which no vehicle can reach; equal
                                               answers and nodes, no search handed over; with --callgrind, at most
                                               5% more instructions in the searches
  time     --ref R --bin B --save S --pieces F the same queries, timed: --rounds rounds, each R with nothing
           [--content DIR]                     underground and B with the pieces of F; the median of the rounds'
                                               ratios of the median search is at most --limit
  line     --bin B --save S --line LIST --out F  the same game with its line in use, saved after --ticks, for
                                               'underground_sync.py --trains'
  load     --bin B --save S --line LIST        the many-vehicle game with its rail line in use: nodes a tick, and
           [--runs 3]                          the game loop's times

For 'time', R may be the unmodified game, patched: a tree without the underground gets the queries alone.

LIST is the list of pieces of the line of the many-vehicle game, which lies beside its savegame, outside the
repository. F holds console commands, such as 'underground ramp 863 45 sw rail free'. R and B are patched builds;
only 'queries' and 'time' need an R. Exit status 1 if a check fails. Run timed and callgrind runs on an idle machine.
"""
import argparse
import collections
import pathlib
import re
import shutil
import statistics
import subprocess
import sys

sys.dont_write_bytecode = True  # importing bench must not leave files in fork/tools
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bench
import chunks

LAB = pathlib.Path(__file__).resolve().parent / "underground_lab"
EDITED = ("src/pathfinder/yapf/yapf_rail.cpp", "src/console_cmds.cpp", "src/openttd.cpp")
SEARCH = re.compile(r"\[YAPF(.)\].*?(\d+) closed.*")
# A console command of the lists that did nothing, which would leave a run measuring the wrong game.
REFUSED = ("underground: not done", "lab: mouth NOT freed", "Command 'lab' not found", "lab: started 0 ")


def edit(path, old, new):
    text = path.read_text()
    if text.count(old) != 1:
        sys.exit(f"{path}: expected one {old!r}")
    path.write_text(text.replace(old, new))


def patch(tree):
    if subprocess.run(["git", "-C", tree, "diff", "--quiet", "HEAD", "--", *EDITED]).returncode:
        sys.exit(f"{tree}: {', '.join(EDITED)} must be unchanged before patching")
    underground = (tree / "src/underground").is_dir()
    for name, source in (("queries", "queries"), ("console", "console" if underground else "console_plain"), ("loop", "loop")):
        shutil.copyfile(LAB / f"{source}.inc", tree / f"src/lab_{name}.inc")
    rail, console, main_loop = (tree / f for f in EDITED)
    rail.write_text(rail.read_text() + '\n#include "../../lab_queries.inc"\n')
    edit(console, "void IConsoleStdLibRegister()\n{\n", '#include "lab_console.inc"\n\nvoid IConsoleStdLibRegister()\n{\n\tIConsole::CmdRegister("lab", ConLab);\n')
    if not underground:
        return  # the loop's timer counts trains underground
    edit(main_loop, "void StateGameLoop()\n{\n", '#include "lab_loop.inc"\n\nvoid StateGameLoop()\n{\n')
    edit(main_loop, "\tPerformanceMeasurer framerate(PerformanceElement::GameLoop);\n",
         "\tPerformanceMeasurer framerate(PerformanceElement::GameLoop);\n\tLabLoopTimer lab_timer;\n")


def unpatch(tree):
    subprocess.run(["git", "-C", tree, "checkout", "--", *EDITED], check=True)
    for name in ("queries", "console", "loop"):
        (tree / f"src/lab_{name}.inc").unlink(missing_ok=True)


def line_commands(listing, ramps):
    """The console commands that build the list's rail line; the list is in the words of the fork it came from."""
    lines = ["lab company 354 113"]
    for word in (line.split() for line in listing.read_text().splitlines()):
        if word[1:2] == ["portal"] and ramps:
            lines += [f"lab mouth {word[2]} {word[3]}", f"underground ramp {word[2]} {word[3]} {word[4]} rail free"]
        elif word[1:2] == ["line"]:
            x1, y1, x2, y2 = map(int, word[2:])
            # The fork's ramps go one tile further than ours, so the run on the plane is one longer at each end.
            lines.append(f"underground rail {min(x1, x2) - 1} {y1} {max(x1, x2) + 1} {y2} x free")
    if ramps:
        lines.append("lab start")
    return lines


def play(a, binary, save, name, lines=(), ticks=1, args=(), env=None, overrides=None, wrapper=None):
    """Load the save, run the commands once, then the ticks; return the run's directory and the game's output."""
    script = ("script mark.log", "echo started", "script", "unpause", "script console.log", *lines, "script")
    run = bench.make_dir(name, "saved", overrides, script=script)
    if wrapper:
        script_path = run / "wrapper.sh"
        script_path.write_text(f"#!/bin/sh\nexec {wrapper} {binary} \"$@\"\n")
        script_path.chmod(0o755)
        binary = script_path
    with bench.game(binary, run, ["-g", str(save), "-v", f"null:ticks={ticks}", *args], env=env) as g:
        g.finish(a.timeout)
        bench.check_running(g)
        output = [text for _, text in g.lines]
    console = (run / "console.log").read_text(errors="replace") if (run / "console.log").exists() else ""
    for refusal in REFUSED:
        if refusal in console:
            sys.exit(f"{name}: a command did nothing: {refusal}; see {run / 'console.log'}")
    return run, output


def state(a):
    ends, searches = {}, {}
    settings = ["setting infrastructure_maintenance 0"]
    line = [c for c in line_commands(a.line, ramps=False)]
    for who, lines in (("without", settings), ("with", settings + line)):
        run, output = play(a, a.bin, a.save, f"lab-state-{who}", lines, a.ticks, ["-d", "yapf=3"],
                           overrides={"gui.autosave_on_exit": "true", "misc.savegame_format": "none"})
        ends[who] = chunks.read(run / "save/autosave/exit.sav")
        searches[who] = [m.group(0) for text in output if (m := SEARCH.search(text))]
    different = chunks.differing(ends["without"], ends["with"], ("GLOG", "UGPC"))
    holds = "UGPC" in ends["with"] and "UGPC" not in ends["without"]
    same = searches["without"] == searches["with"] and searches["with"]
    print(f"state {a.save.name}, {a.ticks} ticks: line underground {holds}; chunks apart from GLOG and UGPC differing {different}; "
          f"searches {len(searches['without'])} and {len(searches['with'])}, {'equal' if same else 'DIFFERENT'}")
    return holds and not different and same


def ask(a, binary, who, lines, env=None):
    out = a.work / f"queries-{a.save.stem}-{who}.txt"
    out.unlink(missing_ok=True)
    wrapper = None
    if a.callgrind:
        wrapper = (f"valgrind --tool=callgrind --collect-atstart=no '--toggle-collect=*LabCounted<*' "
                   f"--callgrind-out-file={a.work / f'callgrind-{a.save.stem}-{who}.out'}")
    _, output = play(a, binary, a.save, f"lab-queries-{who}", [*lines, f"lab queries {out} {a.scale}"], wrapper=wrapper, env=env)
    if not out.exists():
        sys.exit(f"{who}: no answers; is {binary} a patched build?")
    answers = out.read_text().splitlines()
    if len(answers) < 2:
        sys.exit(f"{who}: the savegame has no train, track or station to ask about")
    instructions = next((int(m.group(1)) for text in output if (m := re.search(r"Collected : (\d+)", text))), None)
    if a.callgrind and not instructions:
        sys.exit(f"{who}: callgrind counted nothing")
    return answers, instructions


def queries(a):
    ok = True
    ref, ref_instructions = ask(a, a.ref, "ref", [])
    pieces = [line for line in a.pieces.read_text().splitlines() if line.strip()]
    for case, lines in (("nothing", []), ("pieces", pieces)):
        new, instructions = ask(a, a.bin, case, lines)
        handed = sum(line.endswith("handed=1") for line in new)
        differing = sum(x != y for x, y in zip(ref, new)) + abs(len(ref) - len(new))
        nodes = [sum(int(m.group(1)) for line in answers if (m := re.search(r"closed=(\d+)", line))) for answers in (ref, new)]
        verdict = not differing and not handed
        text = f"queries {a.save.name} {case}: {len(new) - 1} answers, {differing} differing, nodes {nodes[0]} and {nodes[1]}, {handed} handed over"
        if a.callgrind:
            ratio = instructions / ref_instructions
            verdict = verdict and ratio <= 1.05
            text += f", instructions {ref_instructions} and {instructions}, {100 * (ratio - 1):+.2f}%"
        print(f"{text}: {'OK' if verdict else 'FAILED'}", flush=True)
        ok = ok and verdict
    return ok


def time_(a):
    pieces = [line for line in a.pieces.read_text().splitlines() if line.strip()]
    sides = {"unmodified": (a.ref, []), "with pieces": (a.bin, pieces)}
    ratios, totals, ok = [], [], True
    for n in range(1, a.rounds + 1):
        answers, us = {}, {}
        # Turn about, so that a drift of the machine does not fall on one side.
        for who in sorted(sides, reverse=not n % 2):
            times = a.work / f"times-{a.save.stem}-{who.replace(' ', '-')}.txt"
            times.unlink(missing_ok=True)
            answers[who], _ = ask(a, sides[who][0], who.replace(" ", "-"), sides[who][1], {"OPENTTD_LAB_TIMES": str(times)})
            if not times.exists():
                sys.exit(f"{who}: no times; is {sides[who][0]} patched with these sources?")
            us[who] = [float(line.split()[2]) for line in times.read_text().splitlines()]
        ref, new = (answers[who] for who in sides)
        differing = sum(x != y for x, y in zip(ref, new)) + abs(len(ref) - len(new))
        handed = sum(line.endswith("handed=1") for line in new)
        medians = [statistics.median(us[who]) for who in sides]
        ratios.append(medians[1] / medians[0])
        totals.append(sum(us["with pieces"]) / sum(us["unmodified"]))
        ok = ok and not differing and not handed
        print(f"time {a.save.name} round {n}: {len(new) - 1} answers, {differing} differing, {handed} handed over; median search "
              f"{medians[0]:.3f} us unmodified, {medians[1]:.3f} us with pieces, ratio {ratios[-1]:.3f}, of the totals {totals[-1]:.3f}", flush=True)
    ratio = statistics.median(ratios)
    ok = ok and ratio <= a.limit
    print(f"time {a.save.name}: {len(ratios)} rounds, ratios {min(ratios):.3f} to {max(ratios):.3f}, median {ratio:.3f} "
          f"(at most {a.limit}), of the totals {statistics.median(totals):.3f}: {'OK' if ok else 'FAILED'}", flush=True)
    return ok


def line(a):
    run, _ = play(a, a.bin, a.save, "lab-line", line_commands(a.line, ramps=True), a.ticks,
                  overrides={"gui.autosave_on_exit": "true"})
    shutil.copyfile(run / "save/autosave/exit.sav", a.out)
    under = chunks.read(a.out).get("UGVH", b"")
    print(f"line {a.save.name}, {a.ticks} ticks, saved to {a.out}: UGVH {len(under)} bytes")
    return bool(under)


def load(a):
    lines = line_commands(a.line, ramps=True)
    _, output = play(a, a.bin, a.save, "lab-load-nodes", lines, a.ticks, ["-d", "yapf=3"])
    nodes, searches = collections.Counter(), collections.Counter()
    for text in output:
        if m := SEARCH.search(text):
            nodes[m.group(1)] += int(m.group(2))
            searches[m.group(1)] += 1
    # 't' and 'u' are the rail searches of the surface and over both levels, 'r' those of road vehicles.
    rail, road = (sum(nodes[k] for k in kinds) / a.ticks for kinds in ("tu", "r"))
    print(f"load {a.save.name}, {a.ticks} ticks: searches {dict(searches)}; rail nodes a tick {rail:.2f} (at most 8.6), road {road:.2f} (at most 3.37)")
    ok = searches["u"] > 0 and rail <= 8.6 and road <= 3.37
    for n in range(a.runs):
        times = a.work / f"loops-{n}.txt"
        times.unlink(missing_ok=True)
        play(a, a.bin, a.save, "lab-load-times", lines, a.ticks, env={"OPENTTD_LAB_LOOPS": str(times)})
        if not times.exists():
            sys.exit(f"no times: is {a.bin} a patched build?")
        report = times.read_text().splitlines()
        under = [int(line.split()[6]) for line in report[1:]]
        p99 = float(report[0].split()[5])
        print(f"load run {n + 1}: {report[0]}; trains underground at {len(under)} samples {min(under)} to {max(under)}; {report[-1]}", flush=True)
        ok = ok and p99 <= 27 and max(under) > 0 and report[-1].endswith("crashed 0")
    return ok


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("command", choices=["patch", "unpatch", "state", "queries", "time", "line", "load"])
    p.add_argument("tree", nargs="?", type=pathlib.Path)
    for name in ("ref", "bin", "save", "line", "pieces", "content", "baseset", "out"):
        p.add_argument(f"--{name}", type=pathlib.Path)
    p.add_argument("--ticks", type=int, default=27000)
    p.add_argument("--scale", type=int, default=1, help="how many times the list of queries")
    p.add_argument("--runs", type=int, default=3, help="timed runs of 'load'")
    p.add_argument("--rounds", type=int, default=10, help="rounds of 'time'")
    p.add_argument("--limit", type=float, default=1.10, help="of 'time', for rail")
    p.add_argument("--callgrind", action="store_true")
    p.add_argument("--timeout", type=int, default=1500)
    p.add_argument("--work", type=pathlib.Path, default=bench.WORK)
    a = p.parse_args()
    if a.command in ("patch", "unpatch"):
        if a.tree is None:
            p.error("give the source tree")
        (patch if a.command == "patch" else unpatch)(a.tree.resolve())
        return
    needed = {"state": ("bin", "save", "line"), "queries": ("ref", "bin", "save", "pieces"),
              "time": ("ref", "bin", "save", "pieces"), "load": ("bin", "save", "line"),
              "line": ("bin", "save", "line", "out")}[a.command]
    if missing := [f"--{n}" for n in needed if getattr(a, n) is None]:
        p.error(f"{a.command} needs {', '.join(missing)}")
    for name in ("ref", "bin", "save", "line", "pieces", "out"):
        if getattr(a, name):
            setattr(a, name, getattr(a, name).resolve())
    bench.BASESET = (a.baseset or bench.BASESET).resolve()
    bench.CONTENT = a.content and a.content.resolve()
    a.work = bench.WORK = a.work.resolve()
    bench.WORK.mkdir(parents=True, exist_ok=True)
    sys.exit(not {"state": state, "queries": queries, "time": time_, "line": line, "load": load}[a.command](a))


if __name__ == "__main__":
    main()
