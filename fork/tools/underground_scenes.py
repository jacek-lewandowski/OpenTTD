#!/usr/bin/env python3
"""Savegames of the states of the approved prototype of the underground view, to picture the game beside it.

The states come from the prototype's kit (kit/scenes.py) as data; the hidden test case in
src/tests/underground_scenes.cpp builds each on a 256x256 map and saves it. The prototype's (0, 0) is the
game's tile (128, 128). Stops underground are left out, as the game does not have them yet, and so are the
marks of the tools, which the mouse makes in the running game. Of the vehicles only the trains of TRAINS
are there: the game itself drives each from a depot, out of the picture, to its station.

Usage: fork/tools/underground_scenes.py --gfx <dir with the three grf files the kit loads> --out <dir>
       [--test build/openttd_test]
Writes <state>.json and <state>.sav to the directory, and 'oway.sav', the scene of the refusals, and 'lines.sav',
two underground lines with trains for 'underground_sync.py --trains', with 'lines.json' that tells it their tiles.
"""
import argparse
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
KIT = ROOT / "docs/fork/specs/2026-12-24-underground-stations-prototype/kit"
CENTRE = 128
# Far enough for every picture; the prototype's long lines leave the map, the game's end inside it.
REACH = 120
STATES = ["s1", "s2", "s3", "s4a", "s4b", "s5a", "s5b", "s5c", "s5d", "s5f", "s6a", "s6b", "s6c", "s8", "s9",
          "n2", "n3", "n4", "n5a", "n5b", "n5c"]
# The states of the stations' pictures, in which roads underground, which a player cannot build, are left out.
NO_ROADS_BELOW = ("s1", "s2", "s5b")
# What drives the trains of a state, in the prototype's tiles. 'ramps' are added to the scene (mouth, way down,
# wired), along y, each with the underground track behind its mouth cut away. A depot is (tile, way out, wired). A train is
# (depot, station, wagons, engine). 'late' is underground track laid once the trains stand, so that until then
# the only way is to the platform the prototype shows the train at.
TRAINS = {
    "s1": {"ramps": [((2, 36), "nw", True)], "depots": [((2, 37), "nw", True), ((44, -6), "ne", False)],
           "late": [(2, 3, "Y")],
           "trains": [(0, "Borowice Rynek", 3, "electric"), (1, "Borowice Główne", 2, "steam")]},
    "s2": {"ramps": [], "depots": [((29, 3), "ne", False)], "late": [],
           "trains": [(0, "Skalna Góra Dolna", 2, "steam")]},
}
TRAINS["s5b"] = TRAINS["s1"]
# The company colours of the sheet of the signs (n6), which a map of 15 companies can show; named as in the game.
COLOURS = ["granatowy", "bladozielony", "różowy", "żółty", "czerwony", "jasnoniebieski", "zielony", "ciemnozielony",
           "niebieski", "kremowy", "fioletowy", "lila", "pomarańczowy", "brązowy", "szary"]
BITS = {"X": 1, "Y": 2, "N": 4, "S": 8, "W": 16, "E": 32}  # the game's TrackBits of the kit's letters
DIRECTIONS = {(-1, 0): "ne", (0, 1): "se", (1, 0): "sw", (0, -1): "nw"}


def house_ids():
    """House numbers of the building sprites: the table has 16 entries a house, the last stage being complete."""
    text = (ROOT / "src/table/town_land.h").read_text()
    table = text[text.index("_town_draw_tile_data[] = {"):]
    ids = {}
    for i, entry in enumerate(re.findall(r"^\s*M\(([^\n]*)\)", table[:table.index("};")], re.M)):
        sprite = entry.split(",")[2].strip()
        if i % 4 == 3 and sprite.startswith("0x"):
            ids.setdefault(int(sprite, 16), i // 16)
    return ids


def load_kit(gfx):
    """Import the kit beside the graphics it reads, which the repository does not keep."""
    work = pathlib.Path(tempfile.mkdtemp(prefix="underground-kit-"))
    shutil.copytree(KIT, work / "kit")
    (work / "gfx").symlink_to(pathlib.Path(gfx).resolve())
    sys.path.insert(0, str(work / "kit"))
    sys.dont_write_bytecode = True
    import scenes
    return scenes, work


def inside(x, y):
    return -REACH <= x < REACH and -REACH <= y < REACH


def game_tile(x, y):
    return [int(x // 1) + CENTRE, int(y // 1) + CENTRE]


def nearest(tiles, label):
    return min(tiles, key=lambda t: abs(t[0] + 0.5 - label["x"]) + abs(t[1] + 0.5 - label["y"]))


def station_names(scene, labels):
    """The kit's names as what they stand on: a name stands near its station, so it goes to the nearest platform or
    stop of each level it has a part on. Stops underground are left out, and so is a station with nothing else."""
    above, below, removed, waypoints = [], [], [], []
    for l in labels:
        if l["kind"] == "waypoint":
            waypoints.append([*game_tile(l["x"], l["y"]), l["text"]])
        if l["kind"] != "station":
            continue
        if not l["parts"]:
            removed.append([*game_tile(l["x"], l["y"]), l["text"]])
            continue
        surface = None
        if 0 in l["parts"]:
            surface = game_tile(*nearest([*scene.platforms, *scene.stops], l))
            above.append([*surface, l["text"]])
        if 1 in l["parts"] and "train" in l["kinds"]:
            below.append([*game_tile(*nearest(scene.u_platforms, l)), l["text"], surface])
    return {"stations": above, "below": below, "removed": removed, "waypoints": waypoints}


def add_trains(data, trains):
    """Ramps, depots and trains of TRAINS in the data of a state."""
    ramps = {"nw": (0, -1), "ne": (-1, 0), "se": (0, 1), "sw": (1, 0)}
    corners = {(x, y): h for x, y, h in data["corners"]}
    for mouth, down, wired in trains["ramps"]:
        dx, dy = ramps[down]
        x, y = game_tile(*mouth)
        # On flat ground the far edge of the mouth is one step higher.
        for cx, cy in ((x, y), (x + 1, y)) if down == "nw" else ((x, y + 1), (x + 1, y + 1)):
            corners[(cx, cy)] = 1
        data["urail"] = [p for p in data["urail"] if not (p[0] == x and (p[1] - y) * dy <= 0)]
        data["ramps"].append([x, y, down, "rail", wired])
    data["corners"] = [[x, y, h] for (x, y), h in corners.items()]
    late = [[*game_tile(x, y), BITS[track]] for x, y, track in trains["late"]]
    for x, y, bits in late:
        for piece in data["urail"]:
            if piece[:2] == [x, y]:
                piece[2] &= ~bits
    data["late"] = late
    data["depots"] = [[*game_tile(*tile), way, wired] for tile, way, wired in trains["depots"]]
    for x, y, *_ in data["depots"]:
        data["rail"] = [p for p in data["rail"] if p[:2] != [x, y]]
    data["trains"] = [list(t) for t in trains["trains"]]


def describe(scene, houses, name):
    """One state as the data the test case reads: lists of [x, y, value] in the game's tiles."""
    at = lambda table, value: [[x + CENTRE, y + CENTRE, value(v)] for (x, y), v in table.items() if inside(x, y)]
    lines = lambda table: at(table, lambda v: sum(BITS[c] for c in v))
    missing = sorted({sprite for _, sprite in scene.houses.values() if sprite not in houses})
    if missing:
        raise SystemExit(f"no house draws the sprites {missing}")
    wired = {(x, y) for _, x, y in scene.wires}
    ramp_tiles = [t for r in scene.ramps for t in scene.ramp_tiles(r)]
    labels = [l for l in scene.labels if l["level"] == l["own"]]
    data = {
        "centre": [scene.centre[0] + CENTRE, scene.centre[1] + CENTRE],
        "corners": [[x + CENTRE, y + CENTRE, scene.corner(x, y)]
                    for x in range(-REACH, REACH + 1) for y in range(-REACH, REACH + 1) if scene.corner(x, y)],
        "water": [[x, y] for x, y, kind in at(scene.ground, str) if kind == "water"],
        "trees": [[x, y] for x, y, kind in at(scene.ground, str) if kind == "tree"],
        "houses": at(scene.houses, lambda v: houses[v[1]]),
        "rail": lines(scene.rail),
        "road": at(scene.road, int),
        "platforms": at(scene.platforms, str),
        "stops": at(scene.stops, lambda v: v[0]),
        "urail": lines(scene.u_rail),
        "uroad": [] if name in NO_ROADS_BELOW else at(scene.u_road, int),
        "utram": [] if name in NO_ROADS_BELOW else at(scene.u_tram, int),
        "uplatforms": at(scene.u_platforms, str),
        "signals": [[x + CENTRE, y + CENTRE, BITS[track], facing] for level, x, y, track, facing, _ in scene.signals
                    if level == 1 and inside(x, y)],
        "wired": [[x + CENTRE, y + CENTRE] for x, y in wired if inside(x, y)],
        "ramps": [[r["mouth"][0] + CENTRE, r["mouth"][1] + CENTRE, DIRECTIONS[r["d"]], r["kind"],
                   any(t in wired for t in ramp_tiles if t in set(scene.ramp_tiles(r)))] for r in scene.ramps],
        "towns": [[int(l["x"] // 1) + CENTRE, int(l["y"] // 1) + CENTRE, l["text"].split(" (")[0]]
                  for l in labels if l["kind"] == "town"],
        **station_names(scene, labels),
    }
    # A platform of the prototype's underground station lies on the track, which the game's platform replaces.
    platforms = {(x, y) for x, y, _ in data["uplatforms"]}
    data["urail"] = [p for p in data["urail"] if (p[0], p[1]) not in platforms]
    if name in TRAINS:
        add_trains(data, TRAINS[name])
    return data


def empty_scene(town):
    scene = {key: [] for key in ("corners", "stations", "water", "trees", "houses", "rail", "road", "platforms", "stops", "urail",
                                  "uroad", "utram", "wired", "ramps", "tunnels", "objects", "roadworks")}
    scene.update(centre=[CENTRE, CENTRE], towns=[[CENTRE, CENTRE + 60, town]])
    return scene


def sheet():
    """The signs in front of the names on every company colour (n6): for each of 15 companies a station with platforms
    underground only and one on the surface only, apart on the screen. Look at it from both levels."""
    scene = empty_scene("Borowice")
    scene["companies"] = []
    for i, colour in enumerate(COLOURS):
        for column, part in enumerate(("below", "above")):
            # Places of a grid on the screen, five across and three down for each part, turned into tiles.
            across, down = (i % 5) * 7 + column * 3 - 15, (i // 5) * 9 + column * 4 - 11
            scene["companies"].append([CENTRE + (down - across) // 2, CENTRE + (down + across) // 2, part, i, colour])
    return scene


# The scene of the sync check: lines at these rows, from a depot through a mouth, two stations underground and a
# second mouth to a depot, on land of height 1.
LINES = (CENTRE - 8, CENTRE + 8)
ENDS = (CENTRE - 30, CENTRE + 30)  # the depots
PLATFORMS = ((CENTRE - 18, "Zachód"), (CENTRE + 12, "Wschód"))  # the west tile of each, five long


def lines():
    scene = empty_scene("Borowice")
    west, east = ENDS
    corners = {(x, y): 1 for x in range(1, 201) for y in range(1, 201)}
    scene.update(depots=[], trains=[], below=[], uplatforms=[], houses=[], wired=[])
    mouths = (west + 4, "sw"), (east - 4, "ne")
    for n, y in enumerate(LINES):
        scene["depots"] += [[west, y, "sw", False], [east, y, "ne", False]]
        scene["rail"] += [[x, y, BITS["X"]] for x in (*range(west + 1, mouths[0][0]), *range(mouths[1][0] + 1, east))]
        for x, down in mouths:
            # The far edge of the mouth, in the way down, one step higher.
            edge = x + 1 if down == "sw" else x
            corners[(edge, y)] = corners[(edge, y + 1)] = 2
            scene["ramps"].append([x, y, down, "rail", False])
        platforms = [x for west_end, _ in PLATFORMS for x in range(west_end, west_end + 5)]
        scene["urail"] += [[x, y, BITS["X"]] for x in range(mouths[0][0] + 2, mouths[1][0] - 1) if x not in platforms]
        for west_end, name in PLATFORMS:
            scene["uplatforms"] += [[x, y, "X"] for x in range(west_end, west_end + 5)]
            scene["below"].append([west_end, y, f"Borowice {name} {n + 1}", None])
            # Houses over the platforms, for passengers.
            scene["houses"] += [[x, y + dy, 2] for x in range(west_end, west_end + 5) for dy in (-2, 2)]
        scene["trains"].append([2 * n, f"Borowice Zachód {n + 1}", 3, "steam", f"Borowice Wschód {n + 1}"])
    scene["corners"] = [[x, y, h] for (x, y), h in corners.items()]
    return scene


# Where the scene of the refusals has its spots: the tile meant for a mouth, or the piece to work on.
SPOTS = ["house", "object", "road", "track", "water", "slope", "neither", "other_road", "other_track", "town_road",
         "road_works", "piece", "ramp_across", "tunnel_across", "mouth", "other_mouth", "other_piece", "road_ramp",
         "tunnel_into", "under_road", "under_track", "map_edge"]


def spot(name):
    i = SPOTS.index(name)
    if name == "map_edge":
        return (2, CENTRE)
    return (CENTRE - 36 + 14 * (i % 6), CENTRE - 36 + 14 * (i // 6))


def refusals():
    """The blockers of the rows of O-WAY, each on its own spot of a flat map at height 2.

    A mouth is meant for the spot's tile, with the way in from the north-east, so that the ramp runs south-west.
    'other' is the second company; the player's rating with the town is at its lowest.
    """
    scene = empty_scene("Zapora")
    scene["rating"] = -1000
    corners = {(x, y): 2 for x in range(1, 201) for y in range(1, 201)}
    add = lambda kind, name, dx=0, dy=0, *value: scene[kind].append([spot(name)[0] + dx, spot(name)[1] + dy, *value])

    def trench(name):
        """Lower land north and south of the tile behind the mouth, for a tunnel at height 1 under it."""
        x, y = spot(name)
        for cx in range(x - 1, x + 5):
            for cy in [*range(y - 6, y - 3), *range(y + 5, y + 8)]:
                corners[(cx, cy)] = 1
        scene["tunnels"].append([x + 1, y - 4])

    # A small house of the temperate climate.
    add("houses", "house", 0, 0, 2)
    add("objects", "object", 0, 0, 1)  # the lighthouse
    add("road", "road", 0, 0, 10)
    add("rail", "track", 0, 0, 1)
    add("water", "water")
    corners[(spot("slope")[0] + 1, spot("slope")[1] + 1)] = 3
    # At height 0 nothing can sink, and a house behind keeps the far edge from rising.
    x, y = spot("neither")
    for cx in range(x - 2, x + 4):
        for cy in range(y - 2, y + 4):
            corners[(cx, cy)] = 1
    for cx in range(x - 1, x + 3):
        for cy in range(y - 1, y + 3):
            corners[(cx, cy)] = 0
    for dx in (-1, 1):
        add("houses", "neither", dx, 0, 2)
    # A house behind, so that the near edge has to sink, with what is in front of it.
    for name, kind, value in (("other_road", "road", (10, "other")), ("other_track", "rail", (1, "other")),
                              ("town_road", "road", (10,)), ("road_works", "road", (10, "own"))):
        add("houses", name, 1, 0, 2)
        for dx in (-3, -2, -1):
            add(kind, name, dx, 0, *value)
    add("roadworks", "road_works", -1, 0)
    for dy in (-2, -1, 0, 1, 2):
        add("urail", "piece", 1, dy, 2)
    add("ramps", "ramp_across", 1, -2, "se", "rail", False)
    trench("tunnel_across")
    add("ramps", "mouth", 0, 0, "sw", "rail", False)
    add("rail", "mouth", -1, 0, 1)
    add("ramps", "other_mouth", 0, 0, "sw", "rail", False, "other")
    for dx in (-1, 0, 1):
        add("urail", "other_piece", dx, 0, 1, "other")
    add("ramps", "road_ramp", 0, 0, "sw", "road", False)
    add("road", "road_ramp", -1, 0, 10)
    add("ramps", "tunnel_into", 0, 0, "sw", "rail", False)
    x, y = spot("tunnel_into")
    for cx in range(x - 1, x + 5):
        for cy in [*range(y - 6, y - 3), *range(y + 5, y + 8)]:
            corners[(cx, cy)] = 1
    add("uroad", "under_road", 0, 0, 10)
    add("urail", "under_track", 0, 0, 1)
    scene["corners"] = [[x, y, h] for (x, y), h in corners.items()]
    return scene


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--gfx", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--test", default=str(ROOT / "build/openttd_test"))
    args = parser.parse_args()
    out = pathlib.Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    houses = house_ids()
    scenes, work = load_kit(args.gfx)
    try:
        builders = {state[0]: state[4] for state in scenes.STATES}
        for name in STATES:
            (out / f"{name}.json").write_text(json.dumps(describe(builders[name](), houses, name)))
        (out / "n6.json").write_text(json.dumps(sheet()))
        (out / "oway.json").write_text(json.dumps(refusals()))
        (out / "lines.json").write_text(json.dumps(lines()))
    finally:
        shutil.rmtree(work)
    subprocess.run([args.test, "[.scenes]"], cwd=pathlib.Path(args.test).resolve().parent,
                   env={**os.environ, "OTTD_SCENES": str(out)}, check=True)


if __name__ == "__main__":
    main()
