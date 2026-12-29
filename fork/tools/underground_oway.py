#!/usr/bin/env python3
"""Try every refusal of the underground that needs no vehicle, in both views, with the mouse.

Each attempt is made in a paused game of the scene 'oway.sav' of underground_scenes.py. The company's money is
read from the running game's console before and after, and the game is saved before and after: the map arrays,
which are the surface, and the chunk UGPC, which is the underground, must be equal. Two control attempts that
do build something show that the script would see a change.

Usage: fork/tools/underground_oway.py --scene <dir>/oway.sav --out <dir> [--graphics OpenGFX2_Classic.tar]
Prints one line an attempt and keeps a picture of the answer. Exit status 1 if a refusal changed anything or a
control changed nothing. It lasts some ten minutes.
"""
import argparse
import pathlib
import re
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import chunks
from underground_game import Game
from underground_scenes import spot

LEVELS = ("MAPT", "MAPH", "MAPO", "MAP2", "M3LO", "M3HI", "MAP5", "MAPE", "MAP7", "MAP8", "UGPC")
RAIL, ROAD, DOCKS = "shift+F7", "shift+F8", "shift+F9"
# The button "Trees of random type" of the tree window, which the hotkey opens without a tool in hand.
RANDOM_TREES = (110, 276)
# What the pointer is shifted by from the middle of a tile, towards one of its edges.
NE, SW = (12, -6), (-12, 6)

BOTH, SURFACE, UNDER = "su", "s", "u"
# (row, spot, tile from the spot, keys, views, pointer). Where the underground view has to click the ramp
# below instead of its mouth, the tile is a pair: the surface view's and the underground view's.
RAMP = [RAIL, "y"]
ATTEMPTS = [
    ("control: track on free land", "house", (-4, 0), [RAIL, "2"], BOTH, (0, 0)),
    *[(f"ramp: {what}", name, (0, 0), RAMP, BOTH, NE) for what, name in (
        ("on a house", "house"), ("on an object", "object"), ("on a road", "road"), ("on track", "track"),
        ("on water", "water"), ("on a slope that is not straight", "slope"),
        ("flat land neither raised nor sunk", "neither"), ("sinking another company's road", "other_road"),
        ("sinking another company's track", "other_track"), ("sinking a town road, rating too low", "town_road"),
        ("sinking a road with road works", "road_works"), ("run into an underground piece", "piece"),
        ("run into another ramp", "ramp_across"), ("run into a tunnel", "tunnel_across"))],
    ("ramp: run off the map", "map_edge", (0, 0), RAMP, BOTH, SW),
    ("track on a ramp", "mouth", ((0, 0), (1, 0)), [RAIL, "2"], BOTH, (0, 0)),
    ("road on a ramp", "mouth", ((0, 0), (1, 0)), [ROAD, "1"], SURFACE, (0, 0)),
    ("tunnel into a ramp", "tunnel_into", (1, -4), [RAIL, "t"], BOTH, (0, 0)),
    ("track on underground road", "under_road", (0, 0), [RAIL, "2"], UNDER, (0, 0)),
    ("another company's ramp: remove track", "other_mouth", ((0, 0), (1, 0)), [RAIL, "2", "r"], BOTH, (0, 0)),
    ("another company's ramp: convert", "other_mouth", ((0, 0), (1, 0)), [RAIL, "ctrl+bracketright", "c"], BOTH, (0, 0)),
    ("another company's ramp: dynamite", "other_mouth", ((0, 0), (1, 0)), [RAIL, "6"], BOTH, (0, 0)),
    ("another company's piece: remove", "other_piece", (0, 0), [RAIL, "2", "r"], UNDER, (0, 0)),
    ("another company's piece: dynamite", "other_piece", (0, 0), [RAIL, "6"], UNDER, (0, 0)),
    ("a ramp's only road: remove", "road_ramp", ((0, 0), (1, 0)), [ROAD, "1", "r"], SURFACE, (0, 0)),
    ("mouth: raise", "mouth", (0, 0), ["w"], BOTH, (0, 0)),
    ("mouth: lower", "mouth", (0, 0), ["q"], BOTH, (0, 0)),
    ("mouth: plant trees", "mouth", (0, 0), ["shift+F11", RANDOM_TREES], BOTH, (0, 0)),
    ("mouth: station", "mouth", (0, 0), [RAIL, "9"], BOTH, (0, 0)),
    ("mouth: waypoint", "mouth", (0, 0), [RAIL, "8"], BOTH, (0, 0)),
    ("mouth: lock", "mouth", (0, 0), [DOCKS, "2"], BOTH, (0, 0)),
]
VIEWS = {"s": "surface", "u": "underground"}


class Oway(Game):
    def money(self, name):
        """The player's company's money, from the console of the running game."""
        self.console(f"script {name}.log", "companies", "script")
        text = (self.run / f"{name}.log").read_text()
        return int(re.search(r"#:1\(.*?Money: (-?\d+)", text)[1])

    def state(self, name):
        self.console(f"save {name}", pause=1.0)
        return chunks.read(next(self.run.rglob(f"{name}.sav")))


def attempt(game, number, row, name, tile, keys, view, pointer):
    x, y = spot(name)
    if isinstance(tile[0], tuple):
        tile = tile[view == "u"]
    game.key("Delete")
    game.console(f"scrollto instant {x + tile[0]} {y + tile[1]}")
    money, state = game.money(f"m{number}{view}a"), game.state(f"s{number}{view}a")
    if view == "u":
        game.key("n")
    for key in keys:
        if isinstance(key, str):
            game.key(key, 0.8)
        else:
            game.click(*key)
    at = (game.middle[0] + pointer[0], game.middle[1] + pointer[1])
    game.click(*at)
    game.shot(f"{number:02}_{view}", park=False)
    game.key("Delete")
    if view == "u":
        game.key("n")
    after_money, after = game.money(f"m{number}{view}b"), game.state(f"s{number}{view}b")
    changed = chunks.differing(state, after)
    levels = [chunk for chunk in changed if chunk in LEVELS]
    control = row.startswith("control")
    good = (money != after_money and bool(levels)) if control else (money == after_money and not levels)
    print(f"{number:02} | {row} | {VIEWS[view]} | money {money} -> {after_money} | levels changed: "
          f"{levels or 'none'} | {'ok' if good else 'NOT OK'}", flush=True)
    return good


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--scene", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--graphics")
    parser.add_argument("--only", help="attempts whose row contains this text")
    args = parser.parse_args()
    good = total = 0
    with Oway(args.out, ["-g", str(pathlib.Path(args.scene).resolve()), "-d", "desync=2"], graphics=args.graphics) as game:
        game.console("pause")
        for number, (row, name, tile, keys, views, pointer) in enumerate(ATTEMPTS):
            if args.only and args.only not in row and not row.startswith("control"):
                continue
            for view in views:
                good += attempt(game, number, row, name, tile, keys, view, pointer)
                total += 1
    print(f"underground_oway: {good} of {total} attempts as expected")
    sys.exit(good != total)


if __name__ == "__main__":
    main()
