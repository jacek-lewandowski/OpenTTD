#!/usr/bin/env python3
"""The road and tram tools underground, each tried with the mouse in the running game, by button and by hotkey.

Underground every tool but dynamite must say that it works on the surface only, change nothing and cost nothing, and
the ramp hotkey must do nothing. Before and after each attempt the company's money is read from the console and the
game is saved: the money, the map arrays (the surface) and the chunk UGPC (the underground) must be equal. Two controls show
that the script would see a change: the same road tool on the surface builds, and dynamite underground removes road
and tramway built by the console command. A picture of each answer is kept; look at them, as an attempt that armed no
tool would pass too.

The save must be one in which both road and tramway types are on offer, so it needs a tram add-on; the tram
toolbar is opened from its menu of the main toolbar. Positions are those of a window of 1280x800.

With --pictures it tries nothing, and keeps pictures of both toolbars in both views at 640x480 and 1920x1080 instead,
of the program named with --bin, to set beside another's.

Usage: fork/tools/underground_road_off.py --save <game.sav> --content <dir with newgrf, content_download> --out <dir>
       [--pictures] [--bin build/openttd]
Exit status 1 if an attempt changed anything or a control changed nothing. It lasts some ten minutes.
"""
import argparse
import itertools
import pathlib
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import chunks
from underground_game import Game
from underground_oway import LEVELS, Oway

TOOLBAR_Y = 48
# (name, hotkey, button's x in the road toolbar, in the tram toolbar). The tram toolbar has no one-way button.
TOOLS = [
    ("x", "1", 699, 721), ("y", "2", 721, 743), ("autoroad", "3", 743, 765), ("depot", "5", 787, 809),
    ("waypoint", "9", 809, 831), ("bus", "6", 831, 853), ("truck", "7", 853, 875), ("bridge", "b", 908, 908),
    ("tunnel", "t", 942, 942), ("convert", "c", 986, 986),
]
# Buttons that change what another tool does: pressed after the autoroad.
MODIFIERS = [("remove", "r", 964, 964), ("one-way", "8", 875, None)]
AUTOROAD = TOOLS[2]
DYNAMITE = ("dynamite", "4", 765, 787)
# The road and tram toolbars have no ramp button; its hotkey is all there is to try.
RAMP = ("ramp", "y", None, None)
# The main toolbar's tramway button and the first entry of its menu.
TRAM_MENU = ((847, 11), (900, 49))
# By the width of the screen: the main toolbar's tramway button and the first entry of its menu.
PICTURE_SIZES = {(640, 480): ((502, 11), (500, 49)), (1920, 1080): ((1170, 11), (1200, 49))}
# Where the refused tools are clicked: beside what their pickers cover. Grass for the control on the surface.
SPOT, GRASS = (640, 620), (200, 650)
DYNAMITE_TILE = (60, 60)


def open_toolbar(game, tram, tram_menu=TRAM_MENU):
    if tram:
        for point in tram_menu:
            game.click(*point)
    else:
        game.key("shift+F8", 0.8)


def select(game, how, tram, tool):
    name, key, road_x, tram_x = tool
    if how == "key":
        game.key(key, 0.8)
    else:
        game.click(tram_x if tram else road_x, TOOLBAR_Y)


# The console appends to a log of the same name, so each attempt reads from logs of its own.
NUMBERS = itertools.count()


def attempt(game, label, under, tram, how, tools, at, changes, prepare=None, price=False):
    """One click on the map with the tools selected in turn; 'changes' says whether something must change, 'price'
    whether it costs money."""
    number = next(NUMBERS)
    game.key("Delete")
    if under:
        game.key("n")
    if prepare is not None:
        prepare()
    money, state = game.money(f"m{number}a"), game.state("before")
    open_toolbar(game, tram)
    for tool in tools:
        select(game, how, tram, tool)
    game.click(*at)
    game.shot(label.replace(" ", "_"), park=False)
    game.key("Delete")
    after_money, after = game.money(f"m{number}b"), game.state("after")
    if under:
        game.key("n")
    changed = [chunk for chunk in chunks.differing(state, after) if chunk in LEVELS]
    good = (bool(changed) and (not price or after_money < money)) if changes else (money == after_money and not changed)
    print(f"{label} | money {money} -> {after_money} | levels changed: {changed or 'none'} | "
          f"{'ok' if good else 'NOT OK'}", flush=True)
    return good


def pictures(save, links, out, binary):
    """Both toolbars in both views at each size."""
    for size, tram_menu in PICTURE_SIZES.items():
        with Game(out / str(size[0]), ["-g", str(save)], size=size, links=links, binary=binary, wait=40) as game:
            game.console("pause")
            for view in ("surface", "under"):
                for tram in (False, True):
                    game.key("Delete")
                    open_toolbar(game, tram, tram_menu)
                    game.shot(f"{'tram' if tram else 'road'}-{view}")
                game.key("Delete")
                game.key("n")
        print(f"pictures at {size[0]}x{size[1]} kept in {out / str(size[0])}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--save", required=True, type=pathlib.Path)
    parser.add_argument("--content", required=True, type=pathlib.Path)
    parser.add_argument("--out", required=True, type=pathlib.Path)
    parser.add_argument("--pictures", action="store_true")
    parser.add_argument("--bin", type=pathlib.Path, help="the game to picture, instead of build/openttd")
    args = parser.parse_args()
    links = {name: args.content.resolve() / name for name in ("newgrf", "content_download")
             if (args.content / name).is_dir()}
    if args.pictures:
        pictures(args.save.resolve(), links, args.out.resolve(), args.bin and args.bin.resolve())
        return
    results = []
    with Oway(args.out, ["-g", str(args.save.resolve())], links=links, wait=40) as game:
        game.console("pause", "setting command_pause_level 3")
        rounds = [(tram, how) for tram in (False, True) for how in ("button", "key")]
        for tram, how in rounds:
            kind, column = ("tram", 3) if tram else ("road", 2)
            for tool in TOOLS:
                results.append(attempt(game, f"{kind} {tool[0]} {how}", True, tram, how, [tool], SPOT, False))
            for modifier in MODIFIERS:
                if modifier[column] is not None:
                    results.append(attempt(game, f"{kind} {modifier[0]} {how}", True, tram, how,
                                           [AUTOROAD, modifier], SPOT, False))
            if how == "key":
                results.append(attempt(game, f"{kind} ramp hotkey", True, tram, how, [RAMP], SPOT, False))
        # Each on grass of its own, as road built twice changes nothing.
        for i, (tram, how) in enumerate(rounds):
            kind = "tram" if tram else "road"
            at = (GRASS[0] + 45 * i, GRASS[1] + 20 * i)
            results.append(attempt(game, f"control {kind} surface autoroad {how}", False, tram, how, [AUTOROAD], at, True,
                                   price=True))
        # Last, as they move the view away.
        for tram, how in rounds:
            kind = "tram" if tram else "road"

            def lay():
                x, y = DYNAMITE_TILE
                game.console(f"scrollto instant {x} {y}", f"underground {kind} {x} {y} {x} {y} x free")

            results.append(attempt(game, f"control {kind} dynamite {how}", True, tram, how, [DYNAMITE], game.middle,
                                   True, lay))
    print(f"underground_road_off: {sum(results)} of {len(results)} attempts as expected")
    sys.exit(not all(results))


if __name__ == "__main__":
    main()
