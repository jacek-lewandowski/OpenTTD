#!/usr/bin/env python3
"""How long the main view takes to draw, and whether two programs draw the same picture of it.

Usage: draw_speed.py <savegame> <name>=<program> [<name>=<program> ...] --tile <x> <y> --out <dir> [options]

Each program is started on the savegame under Xvfb, paused, and its console command 'drawtest' redraws the whole
view. The programs take turns, round by round; the first one is what the others are compared with. A program
needs a build with SDL (see underground_game.py). With --hw it runs with hardware acceleration ('sdl-opengl',
the 40bpp-anim blitter), without it with 'sdl' and the 32bpp animation blitter. The graphics come from build/baseset.

The game is held on one CPU core with a process of the lowest priority beside it, so that the core does not sleep
between two frames: otherwise most frames take a few times as long as the shortest one.

Needs Xvfb, xdotool, ImageMagick's import and Pillow. Linux only.
"""
import argparse
import os
import pathlib
import re
import statistics
import subprocess
import sys
import threading
import time
import tty

from PIL import Image, ImageChops

import underground_game

WIDTH, HEIGHT = 1920, 1080
# The toolbar above and the status bar below the view change by themselves.
COMPARED = (0, 40, WIDTH, HEIGHT - 80)
VIEWS = (("surface", "off"), ("underground", "on"))


class Console:
    """What the console of a game prints, read while it runs: a log file in the game would be read too late."""

    def __init__(self, game):
        self.game = game
        self.got = bytearray()
        master, slave = os.openpty()
        tty.setraw(slave)
        (game.run / "console.log").symlink_to(os.ttyname(slave))
        threading.Thread(target=self._read, args=(master,), daemon=True).start()
        game.console("script console.log", "pause")

    def _read(self, master):
        while True:
            self.got.extend(os.read(master, 4096))

    def results(self):
        return re.findall(r"drawtest: \d+ frames, viewport drawing ms: median ([\d.]+), shortest ([\d.]+)",
                          self.got.decode(errors="replace"))

    def drawtest(self, frames):
        """Median and shortest milliseconds of the redraws. The game closes the console itself."""
        before = len(self.results())
        self.game.key("grave")
        self.game.xdo("type", "--delay", "25", f"drawtest {frames}")
        self.game.key("Return", 0.1)
        self.game.move(self.game.size[0] - 2, self.game.size[1] - 2, 0.1)
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline:
            if len(self.results()) > before:
                return tuple(float(value) for value in self.results()[-1])
            time.sleep(0.2)
        raise SystemExit(f"no result of drawtest, see {self.game.log}")


def pin(pid, core):
    for task in pathlib.Path(f"/proc/{pid}/task").iterdir():
        os.sched_setaffinity(int(task.name), {core})


def measure(args, name, binary, turn):
    """One game of one program: {(zoom, view): (median, shortest)}, the pictures and the blitter it loaded."""
    cores = sorted(os.sched_getaffinity(0))
    command = ["-g", str(args.savegame.resolve()), "-d", "driver=1", "-v", "sdl-opengl" if args.hw else "sdl"]
    if args.blitter:
        command += ["-b", args.blitter]
    links = dict(link.split("=", 1) for link in args.link)
    with underground_game.Game(args.out / f"{name}-{turn}", command, size=(WIDTH, HEIGHT), binary=binary,
                               graphics=args.graphics, links={k: pathlib.Path(v).resolve() for k, v in links.items()},
                               display=args.display, wait=args.wait) as game:
        console = Console(game)
        game.console(f"scrollto instant {args.tile[0]} {args.tile[1]}", pause=2)
        pin(game.process.pid, cores[-1])
        pin(game.screen.pid, cores[0])
        spinner = subprocess.Popen(["nice", "-n", "19", sys.executable, "-c", "while True: pass"], env=game.env)
        try:
            pin(spinner.pid, cores[-1])
            times, pictures = {}, {}
            for zoom in args.zoom:
                game.console(f"zoomto {zoom}", pause=1)
                for view, switch in VIEWS:
                    game.console(f"underground view {switch}", pause=1)
                    console.drawtest(args.frames)  # the first one loads pictures from the disk
                    times[zoom, view] = console.drawtest(args.frames)
                    if turn == 0:
                        pictures[zoom, view] = game.shot(f"zoom{zoom}-{view}", pause=1.5)
        finally:
            spinner.kill()
            spinner.wait()
        log = game.log.read_text(errors="replace")
    loaded = re.findall(r"loaded (blitter|video driver) '([^']+)'", log)
    return times, pictures, ", ".join(f"{kind} {what}" for kind, what in dict(loaded).items())


def differing_pixels(first, second):
    a, b = (Image.open(path).convert("RGB").crop(COMPARED) for path in (first, second))
    difference = ImageChops.difference(a, b)
    return sum(1 for pixel in difference.getdata() if pixel != (0, 0, 0))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("savegame", type=pathlib.Path)
    parser.add_argument("programs", nargs="+", metavar="name=program")
    parser.add_argument("--out", type=pathlib.Path, required=True, help="directory for the games and the pictures")
    parser.add_argument("--hw", action="store_true", help="with hardware acceleration")
    parser.add_argument("--blitter", help="blitter to ask for")
    parser.add_argument("--rounds", type=int, default=6, help="an even number, so that each order comes equally often")
    parser.add_argument("--frames", type=int, default=200)
    parser.add_argument("--tile", type=int, nargs=2, required=True, metavar=("X", "Y"), help="middle of the view")
    parser.add_argument("--zoom", type=int, nargs="+", default=[2, 5], help="zoom levels, 2 is normal, 5 the farthest")
    parser.add_argument("--graphics", help="graphics set to play with, a .tar file")
    parser.add_argument("--link", action="append", default=[], metavar="name=target",
                        help="put a link into the game's directory, such as content_download=<dir>")
    parser.add_argument("--display", default=":95")
    parser.add_argument("--wait", type=int, default=45, help="seconds the game gets to load the savegame")
    args = parser.parse_args()

    programs = [program.split("=", 1) for program in args.programs]
    for name, binary in programs:
        if not os.access(binary, os.X_OK):
            parser.error(f"{name}: {binary} is not a program")
    if os.path.exists(f"/tmp/.X{args.display.lstrip(':')}-lock"):
        parser.error(f"display {args.display} is taken, give another with --display")

    # What this check needs on top of the configuration every game of underground_game.py starts with.
    underground_game.CONFIG = underground_game.CONFIG.replace(
        "[misc]\n", f"[misc]\nvideo_hw_accel = {'true' if args.hw else 'false'}\n").replace(
        "[gui]\n", "[gui]\nnewgrf_developer_tools = true\n")

    times, pictures, loaded = {}, {}, {}
    for turn in range(args.rounds):
        # Every other round the other way round, so that a slow drift of the machine falls on all alike.
        for name, binary in programs if turn % 2 == 0 else programs[::-1]:
            result, shots, loaded[name] = measure(args, name, pathlib.Path(binary).resolve(), turn)
            pictures.setdefault(name, {}).update(shots)
            for key, value in result.items():
                times.setdefault((name, *key), []).append(value)
            print(f"round {turn} {name}: " + ", ".join(f"zoom {z} {v} {m:.3f}" for (z, v), (m, _) in result.items()),
                  flush=True)

    base = programs[0][0]
    for name, _ in programs:
        print(f"{name}: {loaded[name]}")
    different = 0
    for zoom in args.zoom:
        for view, _ in VIEWS:
            reference = statistics.median(m for m, _ in times[base, zoom, view])
            for name, _ in programs:
                medians = [m for m, _ in times[name, zoom, view]]
                median = statistics.median(medians)
                line = (f"zoom {zoom} {view:11} {name}: median {median:.3f} ms ({median / reference - 1:+.1%}),"
                        f" rounds {' '.join(f'{m:.2f}' for m in medians)}")
                if name != base:
                    pixels = differing_pixels(pictures[base][zoom, view], pictures[name][zoom, view])
                    different += pixels
                    line += f", {pixels} pixels differ from {base}"
                print(line)
    return 1 if different else 0


if __name__ == "__main__":
    sys.exit(main())
