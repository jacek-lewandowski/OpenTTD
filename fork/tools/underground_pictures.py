#!/usr/bin/env python3
"""Picture the states of the approved prototype of the underground view in the running game.

For each state, size and graphics set it loads the scene of underground_scenes.py into a new, paused game,
does what the state shows with the mouse, and keeps a picture of the surface and one of the underground, both
centred as the prototype's. Beside them it writes the prototype's own picture of the same size: its picture of
the world, cut in the middle, with its overlay of names and tooltips. Needs Pillow.

t1 (the join window) and t2 (removing) picture tools of stations that the prototype does not show, on the scene
of s1. n6, the sheet of the signs on the company colours, is a picture at 1920x1080 only, beside the prototype's.

Usage: fork/tools/underground_pictures.py --scenes <dir> --out <dir> [--graphics OpenGFX2_Classic.tar]
                                          [--only s1,s2] [--binary openttd]
The size 1920x1080 needs a binary built with SDL (underground_game.py).
Writes <state>-<surface|under>-<width>-<proto|gfx8|classic>.png. It lasts some twenty minutes.
"""
import argparse
import pathlib
import shutil
import sys

from PIL import Image

sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from underground_game import ROOT, Game

PROTOTYPE = ROOT / "docs/fork/specs/2026-12-24-underground-stations-prototype/img"
SIZES = ((1920, 1080), (640, 480))
VIEWS = ("surface", "under")
RAIL = "shift+F7"
NE = (12, -6)  # towards the edge through which the way into the mouth of the prototype's states leads

# What each state does, with tiles in the prototype's numbers: (toolbar, keys, action, tiles, pointer).
ACTIONS = {
    "s5a": (RAIL, ["4"], "drag", [(5, -4), (5, 4)], (0, 0)),
    "s5b": (RAIL, ["9"], "drag", [(4, -1), (5, 2)], (0, 0)),
    "t1": (RAIL, ["9"], "join", [(4, -1), (4, 2)], (0, 0)),
    "t2": (RAIL, ["9", "r"], "drag", [(2, -2), (2, 2)], (0, 0)),
    "n4": (None, [], "transparent", [], (0, 0)),
    "n5a": (None, [], "menu", [], (0, 0)),
    "n5b": (None, [], "menu", ["under"], (0, 0)),
    "n5c": (None, [], "menu", ["surface"], (0, 0)),
    "s5c": (RAIL, ["y"], "hover", [(0, 0)], NE),
    "s5d": (RAIL, ["y"], "hover", [(0, 0)], NE),
    "s5f": (RAIL, ["y"], "hover", [(0, 0)], NE),
    "s6a": (RAIL, ["y"], "click", [(2, 5)], NE),
    # Not the prototype's (1, -5): a house stands there, and in a town at height 0 the run is the mouth's tile alone.
    "s6b": (RAIL, ["y"], "click", [(1, -12)], NE),
    "s6c": (RAIL, ["2"], "click", [(-3, 3)], (0, 0)),
    "s8": (None, [], "button", [], (0, 0)),
}
STATES = ["s1", "s2", "s3", "s4a", "s4b", "s5a", "s5b", "s5c", "s5d", "s5f", "s6a", "s6b", "s6c", "s8", "s9",
          "n2", "n3", "n4", "n5a", "n5b", "n5c", "n6", "t1", "t2"]
# The states that use another's scene and have no picture of the prototype's.
TOOL_SCENES = {"t1": "s1", "t2": "s1"}
ZOOMED_OUT = ("s9", "n3")
# The settings button of the main toolbar, by the width of the screen, and the rows of its two entries of names.
SETTINGS = {1920: 656, 640: 50}
MENU_ROWS = {"under": 178, "surface": 188}
# Where the toolbar button of the view is, by the width of the screen.
BUTTON = {1920: (1095, 11), 640: (440, 11)}
# Where a state's tile is off the prototype's frame, the game's picture is moved by this many tiles.
MOVE = {"s6b": (0, -8)}


def prototype(state, view, size, out):
    """The prototype's screen of this size, as its page composes it."""
    w, h = size
    world = Image.open(PROTOTYPE / "world" / ("surface" if view == "surface" else "ghosts") / f"{state}.png")
    left, top = (world.width - w) // 2, (world.height - h) // 2
    screen = world.crop((left, top, left + w, top + h)).convert("RGBA")
    overlay = Image.open(PROTOTYPE / "ui" / f"{state}-{'surface' if view == 'surface' else 'under'}-{w}-1-pl.png")
    screen.alpha_composite(overlay.convert("RGBA"))
    screen.convert("RGB").save(out / f"{state}-{view}-{w}-proto.png")


def screen_of(game, tile):
    """The middle of a tile on the screen, for land as high as at the tile in the middle of the picture."""
    x, y = tile
    return game.middle[0] + 32 * (y - x), game.middle[1] + 16 * (x + y)


def open_menu(game):
    game.click(SETTINGS[game.size[0]], 11)


def toggle_names(game, entries):
    for entry in entries:
        open_menu(game)
        game.click(SETTINGS[game.size[0]] + 64, MENU_ROWS[entry])


def act(game, state, view, centre):
    toolbar, keys, action, tiles, shift = ACTIONS.get(state, (None, [], None, [], (0, 0)))
    name = f"{state}-{view}"
    if view == "under":
        game.key("n")
    if toolbar:
        game.key(toolbar, 0.8)
        for key in keys:
            game.key(key, 0.8)
    entries = tiles if action == "menu" else []
    points = [] if action == "menu" else [
        tuple(p + s for p, s in zip(screen_of(game, (x - centre[0], y - centre[1])), shift)) for x, y in tiles]
    if action == "drag":
        game.move(*points[0])
        game.xdo("mousedown", 1)
        for step in range(1, 7):
            game.move(*(a + (b - a) * step // 6 for a, b in zip(*points)), 0.1)
        game.shot(name, park=False)
        game.key("Delete")
        game.xdo("mouseup", 1)
    elif action in ("hover", "click"):
        if action == "click":
            game.click(*points[0])
        else:
            game.move(points[0][0] - 3, points[0][1], 0.1)
            game.move(*points[0], 1.0)
        game.shot(name, park=False)
    elif action == "join":
        game.xdo("keydown", "ctrl")
        game.move(*points[0])
        game.xdo("mousedown", 1)
        game.move(*points[1], 0.4)
        game.xdo("mouseup", 1)
        game.xdo("keyup", "ctrl")
        game.shot(name)
    elif action == "transparent":
        game.key("ctrl+1")
        game.shot(name)
        game.key("ctrl+1")
    elif action == "menu":
        toggle_names(game, entries)
        open_menu(game)
        game.shot(name, park=False)
        game.key("Delete")  # closes the menu
        toggle_names(game, entries)
    elif action == "button":
        game.move(*BUTTON[game.size[0]], 1.0)  # resting on it shows the tooltip
        game.shot(name, park=False)
    else:
        game.shot(name)
    game.key("Delete")
    if view == "under":
        game.key("n")
    return game.out / f"{name}.png"


def main():
    import json
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--scenes", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--graphics")
    parser.add_argument("--only")
    parser.add_argument("--width", type=int, choices=[w for w, _ in SIZES], help="one size only")
    parser.add_argument("--display", default=":87")
    parser.add_argument("--binary", help="the game to run, instead of build/openttd")
    args = parser.parse_args()
    scenes, out = pathlib.Path(args.scenes).resolve(), pathlib.Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    states = args.only.split(",") if args.only else STATES
    sets = {"gfx8": None, **({"classic": args.graphics} if args.graphics else {})}
    for state in states:
        scene = TOOL_SCENES.get(state, state)
        centre = json.loads((scenes / f"{scene}.json").read_text())["centre"]
        move = MOVE.get(state, (0, 0))
        centre = (centre[0] - 128 + move[0], centre[1] - 128 + move[1])
        sizes = SIZES[:1] if state == "n6" else SIZES
        if state == "n6":
            shutil.copy(PROTOTYPE / "names/sheet-1.png", out / "n6-sheet-proto.png")
        for size in [s for s in sizes if args.width in (None, s[0])]:
            for view in VIEWS:
                if state not in TOOL_SCENES and state != "n6":
                    prototype(state, view, size, out)
            for graphics, tar in sets.items():
                with Game(out / "games" / f"{state}-{size[0]}-{graphics}", ["-g", str(scenes / f"{scene}.sav")],
                          size=size, graphics=tar, language="polish.lng",
                          display=args.display, binary=args.binary) as game:
                    # The station tool shows what a station would cover, as the prototype's does.
                    game.console("pause", "setting gui.station_show_coverage 1", f"zoomto {4 if state in ZOOMED_OUT else 2}",
                                 f"scrollto instant {128 + centre[0]} {128 + centre[1]}")
                    game.key("Delete")
                    for view in VIEWS:
                        shutil.copy(act(game, state, view, centre), out / f"{state}-{view}-{size[0]}-{graphics}.png")
                print(f"{state} {size[0]} {graphics}", flush=True)


if __name__ == "__main__":
    main()
