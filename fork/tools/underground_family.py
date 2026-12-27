#!/usr/bin/env python3
"""A line with stations under a town of a player's game, built by console commands and served by its add-on trains.

On a copy of the savegame, the lab build ('underground_lab.py patch') finds a town with room beside it for a depot
and a mouth, builds there the depot and, by the console command 'underground', a ramp, a line under the town and
two stations, buys a copy of a passenger train of the game and orders it between them. The game under test then
runs the saved line for --days under Xvfb and reports the console's 'fps'; the unmodified game runs the original
savegame as long. Checked: the train loaded underground and was paid for what it brought (its profit rose between
two saves, which its running costs alone only lower), the game under test logs no line that the unmodified game
does not, and each game ends cleanly when the script stops it. One known fault is named and let through: Allegro's
handler of that signal calls abort() when the signal arrives while it holds the display, which the game logs as a
crash (status 2). 366 days take some 15 minutes a game.

Usage: fork/tools/underground_family.py --save <copy of a game.sav> --content <dir with its newgrf,
       content_download, ...> --lab <lab build>/openttd --ref <unmodified>/openttd --out <dir> [--bin openttd]
       [--days 366]
Exit status 1 if a check fails.
"""
import argparse
import datetime
import itertools
import json
import pathlib
import re
import signal
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import chunks
import underground_sync
from underground_game import ROOT, Game

LENGTH = 8  # of each platform
GAP = 8  # between the two platforms
HOUSES = 12  # at least so many tiles of houses within reach of each platform, for passengers
REACH = 4  # the catchment of a rail station
HOUSE = 3  # the tile type of a house in the map's MAPT
STREET = 3  # surface tiles before a mouth: the depot and two of track
CLEAR = 0  # the tile type of bare land in the map's MAPT
# The way from the depot into the ramp: (name of the console, step).
WAYS = (("sw", (1, 0)), ("ne", (-1, 0)), ("se", (0, 1)), ("nw", (0, -1)))
LOG_TIME = re.compile(r"^\[[^\]]*\]\s*")


def sites(save):
    """Places for the line, nearest a town first: (way, depot, mouth, height, station, station), tiles as (x, y)."""
    state = chunks.read(save, whole=("MAPS", "MAPT", "MAPH", "CITY"))
    size = chunks.record(state["MAPS"])
    width, height = (int.from_bytes(size[k], "big") for k in ("dim_x", "dim_y"))
    kinds, heights = state["MAPT"], state["MAPH"]
    towns = [(t["xy"] % width, t["xy"] // width) for t in chunks.table(state["CITY"]).values()]

    def houses(start, step):
        """The house tiles within reach of a platform from 'start' on."""
        ends = [start, under(start, step, LENGTH - 1)]
        low, high = [min(e[i] for e in ends) - REACH for i in (0, 1)], [max(e[i] for e in ends) + REACH for i in (0, 1)]
        return sum(0 <= x < width and 0 <= y < height and kinds[y * width + x] >> 4 == HOUSE
                   for x in range(low[0], high[0] + 1) for y in range(low[1], high[1] + 1))

    def level(x, y):
        """The height of a flat tile of bare land, else None."""
        if not (1 <= x < width - 2 and 1 <= y < height - 2) or kinds[y * width + x] >> 4 != CLEAR:
            return None
        corners = {heights[(y + j) * width + x + i] for i in (0, 1) for j in (0, 1)}
        return corners.pop() if len(corners) == 1 else None

    # The two stations lie on both sides of a town's middle, the towns with most houses there first.
    lines = []
    for tx, ty in towns:
        for way, step in WAYS:
            first, second = [(tx + i * step[0], ty + i * step[1]) for i in (-LENGTH - GAP // 2, GAP // 2)]
            least = min(houses(first, step), houses(second, step))
            if least >= HOUSES:
                lines.append((least, way, step, first, second))
    for _, way, (dx, dy), first, second in sorted(lines, reverse=True):
        for back in range(4, 40):
            mouth = (first[0] - back * dx, first[1] - back * dy)
            h = level(*mouth)
            if h is None or back < h + 2:
                continue
            street = [(mouth[0] - i * dx, mouth[1] - i * dy) for i in range(STREET + 1)]
            if all(level(*t) == h for t in street):
                yield way, street[STREET], mouth, h, first, second
                break


class Console(Game):
    """A game whose console answers can be read."""
    numbers = itertools.count()

    def ask(self, *lines, pause=1.0):
        name = f"ask{next(self.numbers)}.log"
        self.console(f"script {name}", *lines, "script", pause=pause)
        return (self.run / name).read_text(errors="replace")

    def date(self):
        found = re.findall(r"Date: (\d+)-(\d+)-(\d+)", self.ask("getdate", pause=0.3))
        return datetime.date(*map(int, found[-1]))

    def run_days(self, days, look=None):
        """Run the game so many days, calling 'look' now and then; return the days run and the console's 'fps'."""
        start = self.date()
        self.console("unpause")
        while (now := self.date()) - start < datetime.timedelta(days=days):
            time.sleep(min(20, max(2, (days - (now - start).days) * 2)))
            if look:
                look()
        fps = self.ask("fps")  # while the game runs, so that its loop is measured
        self.console("pause")
        return (now - start).days, fps

    def running(self):
        """Fail if the game has stopped by itself, which its windows and saves would not show."""
        if self.process.poll() is not None:
            sys.exit(f"the game stopped by itself, status {self.process.returncode}, see {self.log}")

    def log_lines(self):
        return [LOG_TIME.sub("", line) for line in self.log.read_text(errors="replace").splitlines() if line.strip()]


def ending(game):
    """How a game the script has stopped ended, and whether that is acceptable."""
    status = game.process.returncode
    crashes = list(game.run.glob("crash*.json.log"))
    if not crashes and status in (0, -signal.SIGTERM):
        return f"status {status}", True
    if status == 2 and len(crashes) == 1:
        frames = json.loads(crashes[0].read_text())["stacktrace"]
        aborts = [caller for frame, caller in zip(frames, frames[1:]) if "(abort+" in frame]
        # The one call of abort() is Allegro's: see the module's note on its signal handler. A failed assertion of the
        # game reaches that handler by an abort() of its own, and a segmentation fault there ends with status 1.
        if len(aborts) == 1 and "liballeg" in aborts[0]:
            return f"status 2, known fault: Allegro's signal handler called abort at the stop signal ({crashes[0].name})", True
    return f"status {status}, {len(crashes)} crash log(s), NOT the known fault, see {game.run}", False


def game(a, name, binary, save):
    links = {d: a.content / d for d in ("newgrf", "ai", "game", "content_download") if (a.content / d).is_dir()}
    return Console(a.out / name, ["-g", str(save)], binary=binary, links=links, display=a.display, wait=20)


def under(tile, step, i):
    return tile[0] + step[0] * i, tile[1] + step[1] * i


def build(g, places):
    """Build the line at the first place that takes it all; return the lines the console said."""
    picked = g.ask("lab pick")
    found = re.search(r"picked train (\d+) of company \d+, (\d+) units long, rail type (\w{4})", picked)
    if not found:
        sys.exit(f"no train to copy: {picked}")
    label = found[3]
    print(picked.strip(), flush=True)
    for way, depot, mouth, h, first, second in places:
        step = dict(WAYS)[way]
        g.console(f"scrollto instant {depot[0]} {depot[1]}")
        answer = g.ask(f"lab depot {depot[0]} {depot[1]} {way} {label}")
        if "lab: depot built" not in answer:
            continue
        ramp = g.ask(f"underground ramp {mouth[0]} {mouth[1]} {way} rail {label} free")
        if "underground: done" not in ramp:
            continue
        # From the lower end of the ramp to the far end of the second platform.
        start, far = under(mouth, step, h + 1), under(second, step, LENGTH - 1)
        low, high = sorted((start, far))
        axis = "x" if step[0] else "y"
        said = [g.ask(f"underground rail {low[0]} {low[1]} {high[0]} {high[1]} {axis} {label} free")]
        # Where the game sank the land for the mouth, the ramp is one tile shorter: the track begins there. Refused
        # where the ramp is that long.
        last = under(mouth, step, h)
        g.ask(f"underground rail {last[0]} {last[1]} {last[0]} {last[1]} {axis} {label} free")
        for station in (first, second):
            north = min(station, under(station, step, LENGTH - 1))
            said.append(g.ask(f"underground station {north[0]} {north[1]} {axis} {LENGTH} {label} free"))
        said.append(g.ask(f"lab train {depot[0]} {depot[1]} {first[0]} {first[1]} {second[0]} {second[1]}"))
        if any("not done" in line or "NOT" in line for line in said):
            sys.exit("the line could not be completed: " + "".join(said))
        print(f"mouth at {mouth}, height {h}, way {way}; platforms from {first} and {second}", flush=True)
        print("".join(said).strip(), flush=True)
        return
    sys.exit("no town of the game has room for the line")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("save", "content", "lab", "ref", "out"):
        p.add_argument(f"--{name}", type=pathlib.Path, required=True)
    p.add_argument("--bin", type=pathlib.Path, default=ROOT / "build/openttd")
    p.add_argument("--days", type=int, default=366)
    p.add_argument("--display", default=":87")
    a = p.parse_args()
    a.save, a.content, a.lab, a.ref, a.bin, a.out = (x.resolve() for x in (a.save, a.content, a.lab, a.ref, a.bin, a.out))
    a.out.mkdir(parents=True, exist_ok=True)

    with game(a, "build", a.lab, a.save) as g:
        g.console("pause", "setting command_pause_level 3", "setting infinite_money true")
        build(g, sites(a.save))
        g.console("save line", pause=3.0)
        line = next(g.run.rglob("line.sav"))
        g.shot("built")
        g.running()
    ends = {"the lab game": ending(g)}

    samples = []  # (profit of this year, of last year) of the train that loads underground

    with game(a, "new", a.bin, line) as g:
        g.console("pause", "setting infinite_money true")

        looks = itertools.count()

        def look():
            name = f"look{next(looks)}"
            g.console(f"save {name}", pause=2.0)
            below, trains = underground_sync.trains_of(next(g.run.rglob(f"{name}.sav")))
            samples.extend((t["profit_this_year"], t["profit_last_year"]) for t in trains
                           if t["last_loading_station"] in below)

        days, fps = g.run_days(a.days, look)
        g.console("save end", pause=3.0)
        end = next(g.run.rglob("end.sav"))
        g.shot("after")
        g.running()
    ends["the game with the line"] = ending(g)
    new_log = g.log_lines()
    with game(a, "ref", a.ref, a.save) as g:
        g.console("pause")
        _, ref_fps = g.run_days(days)
        g.running()
    ends["the unmodified game"] = ending(g)
    ref_log = g.log_lines()

    below, trains = underground_sync.trains_of(end)
    loaded = [t for t in trains if t["last_loading_station"] in below]
    # Within one year only running costs and payments change the profit of this year.
    paid = sum(now[0] > then[0] for then, now in zip(samples, samples[1:]) if now[1] == then[1])
    # Numbers differ from run to run; what a line says does not.
    known = {re.sub(r"\d+", "N", line) for line in ref_log}
    new_only = [line for line in new_log if re.sub(r"\d+", "N", line) not in known]
    print(f"frame rate of the game with the line:\n{fps.strip()}\nof the unmodified game:\n{ref_fps.strip()}")
    print(f"log: {len(new_log)} lines, unmodified game {len(ref_log)}; only with the line: {len(new_only)}")
    for text in new_only:
        print(f"  {text}")
    for name, (text, _) in ends.items():
        print(f"{name} ended with {text}")
    known_faults = sum(fine and "known fault" in text for text, fine in ends.values())
    unclean = sum(not fine for _, fine in ends.values())
    ok = len(loaded) == 1 and paid > 0 and not new_only and not unclean
    print(f"underground_family {'OK' if ok else 'FAILED'}: {days} days, {len(below)} stations underground, {len(loaded)} "
          f"train(s) loaded there, paid between {paid} pairs of {len(samples)} looks, {len(new_only)} log lines the unmodified game does not give, "
          f"{unclean} games ended wrongly, {known_faults} with the known fault at the stop")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
