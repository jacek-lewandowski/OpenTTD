#!/usr/bin/env python3
"""Check that the players of a network game stay in step while both of them build underground.

A server with the scripted company of synccheck.py and two clients, each with a company of its own. The
clients build track, road, tram, ramps and station platforms underground and remove some of it, by the console command,
from scripts that run at the start of a calendar month; the second client joins when the first has built, and
the first goes on building afterwards. No client may report a desync, the states of all three must be equal
chunk by chunk at the end, and they must hold underground pieces (chunk UGPC). The command's 'free' must be
refused to a client.

With --trains the server loads a savegame whose trains run underground, and the trains must be underground when
a client joins and at the end (chunk UGVH). Two kinds of savegame:

- With <name>.json beside it ('underground_scenes.py' writes lines.sav and lines.json): the trains serve stations
  underground, and both clients play in the trains' company, building platforms that join those stations, a
  station the trains pass, and removing platforms, while the trains run; the second joins in the middle. At the
  end each train must have loaded at a station underground and earned money. It lasts about 100 game days.
- Without it ('underground_lab.py line' makes one): nobody builds, a client joins halfway through --days, and
  both run on.

Usage: fork/tools/underground_sync.py [--bin BIN] [--baseset DIR] [--port N] [--save FILE]
       fork/tools/underground_sync.py --trains FILE [--days 30]
Without --trains, or with stations to build, --days is the least number of game days of the run; 30 by default.
Exit status 1 if the check fails.
"""
import argparse
import json
import pathlib
import sys
import time

sys.dont_write_bytecode = True  # importing bench must not leave files in fork/tools
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bench
import chunks
import synccheck
from synccheck import Failed, alarms, check_alive, command, differences, final_state, game_date, wait_for

PIECES = "UGPC"
VEHICLES = "UGVH"
PLATFORM = 2  # UndergroundKind::Platform in a record of the pieces
FRONT_ENGINE = 1  # the bit of a train's 'subtype' that its first vehicle has
ON_LINE = 4  # of the builders' 10 commands on the lines with trains, how many must be sent


def building(x, y, earlier=None):
    """The console lines of one visit of a builder, in a patch of 40 x 16 tiles whose north corner is (x, y).

    Platforms are built in the visit's patch and removed, partly and by dynamite, in the patch of an earlier visit
    (its north corner): a command is quoted against what has arrived, so it cannot remove what the same visit builds."""
    lines = [
        f"underground rail {x} {y} {x + 30} {y}",
        f"underground road {x} {y + 2} {x + 30} {y + 2}",
        f"underground tram {x} {y + 4} {x + 30} {y + 4}",
        f"underground remove {x + 3} {y}",
        f"underground remove {x + 4} {y + 2}",
    ]
    lines += [
        f"underground station {x + 10} {y + 6} x 5 2",
        f"underground station {x + 15} {y + 6} x 2",
        f"underground station {x + 20} {y} x 4",
    ]
    if earlier:
        ex, ey = earlier
        lines += [
            f"underground unstation {ex + 10} {ey + 6} {ex + 11} {ey + 7}",
            f"underground unstation {ex + 20} {ey} {ex + 20} {ey} keeprail",
            f"underground remove {ex + 12} {ey + 6}",
        ]
    # Not every tile of a generated map takes a mouth: try a row of them, the refused ones change nothing.
    for i, (direction, kind) in enumerate((("ne", "rail"), ("sw", "road"), ("nw", "tram"), ("se", "rail"))):
        for j in range(4):
            lines.append(f"underground ramp {x + 8 * j + 2 * i} {y + 8 + 2 * i} {direction} {kind}")
    return lines


def serving(lines, n):
    """The visits of builder n at line n of the scene 'lines' of underground_scenes.py, whose trains run meanwhile.

    A platform beside the western station and two longer ends of the stations join them; a third station lies in the
    middle of the line, which the trains pass. The second visit removes some of it. A command on the line is refused,
    and so not sent, while a train or its reserved path is there: only each visit's first command, on the platform
    beside the line, where no train goes, must be sent."""
    stations = sorted((x, y) for x, y, *_ in lines["below"])
    y = sorted({y for _, y in stations})[n]
    west, east = sorted(x for x, at in stations if at == y)
    middle = (west + east) // 2
    first = [
        f"underground station {west} {y + 1} x 5 1",
        f"underground station {west + 5} {y} x 2",
        f"underground station {middle} {y} x 4",
        f"underground rail {middle - 4} {y + 3} {middle + 4} {y + 3}",
    ]
    second = [
        f"underground unstation {west} {y + 1} {west + 4} {y + 1}",
        f"underground unstation {middle} {y} {middle + 3} {y} keeprail",
        f"underground unstation {west + 5} {y} {west + 6} {y} keeprail",
        f"underground station {east + 5} {y} x 2",
    ]
    return [first, second]


def trains_of(save):
    """The stations with a platform underground in a savegame, and the first vehicle of each of its trains."""
    state = chunks.read(save, whole=(PIECES, "VEHS"))
    below = {p["station"] for p in chunks.table(state.get(PIECES, b"")).values() if p["kind"] == PLATFORM}
    cars = (v["train"][0]["common"][0] for v in chunks.table(state["VEHS"], sparse=True).values() if v["train"])
    return below, [car for car in cars if car["subtype"] & FRONT_ENGINE]


def served(save):
    """How many trains of the savegame last loaded at a platform underground and have earned money, of how many."""
    below, trains = trains_of(save)
    good = [t for t in trains if t["last_loading_station"] in below and t["profit_this_year"] + t["profit_last_year"] > 0]
    return len(good), len(trains)


def client(a, name, visits, games, server, company=""):
    """Start a client that builds each of the visits at the start of a calendar month, and wait until it plays."""
    run = bench.make_dir(name, "saved")
    scripts = [f"scripts/visit{i}.scr" for i in range(len(visits))]
    for i, lines in enumerate(visits):
        if i + 1 < len(visits):
            lines = [*lines, f"schedule on-next-calendar-month {scripts[i + 1]}"]
        lines = [f"script visit{i}.log", *lines, "script"]
        (run / scripts[i]).write_text("\n".join(lines) + "\n")
    if scripts:
        (run / "scripts/on_client.scr").write_text(f"schedule on-next-calendar-month {scripts[0]}\n")
    env = {"LD_PRELOAD": str(bench.preload_lib()), "OTTD_BENCH_PACE_MS": "27"}
    env.update(entry.split("=", 1) for entry in a.client_env)
    seen = len(server.lines)
    game = bench.Game(a.bin, run, ["-n", f"127.0.0.1:{a.port}{company}", "-v", "null:ticks=2000000000", "-d", "net=3,desync=2"],
                      env=env)
    games.append(game)
    wait_for(lambda: any("status = ACTIVE" in text or "has joined the game" in text for _, text in server.lines[seen:]),
             f"{name} in the game", 180, games)
    return game


def play(a, games, lines=None):
    """Two builders: each in a company of its own, or with the scene 'lines' both in its trains' company."""
    run = bench.make_dir("usync-server", "saved")
    (run / "ai").mkdir()
    (run / "ai/syncbot").symlink_to(synccheck.AI)
    save = a.trains if lines else a.save
    server = bench.Game(a.bin, run, ["-D", f"127.0.0.1:{a.port}", "-g", str(save), "-d", "net=4,desync=2,script=5"])
    games.append(server)
    wait_for(server.mark, "start of the server", 180, games)
    command(server, "setting difficulty.infinite_money true")
    # A visit sends more commands at once than a player could, which the server would take for abuse.
    command(server, "setting network.max_commands_in_queue 100")
    company = ""
    if lines:
        command(server, "unpause")  # a scene is saved paused
        company = "#1"
        first, second_visits = serving(lines, 0), serving(lines, 1)
    else:
        command(server, "start_ai SyncBot")
        first = [building(100, 100), building(100, 140, (100, 100))]
        second_visits = [building(200, 100), building(200, 140, (200, 100))]
    # The last line of the first visit asks for 'free', which a client must not get.
    first[0].append("underground rail 100 130 110 130 free")
    one = client(a, "usync-client1", first, games, server, company)
    joined = game_date(server, games)
    days = lambda: (game_date(server, games) - joined).days
    # A scheduled script runs on the first of a month, so by day 35 the first visit is over.
    wait_for(lambda: days() >= 35, "the first visit of the first client", 400, games)
    two = client(a, "usync-client2", second_visits, games, server, company)
    second = days()
    # The server saved its state for the joining client; what it held then is read from a save made now.
    command(server, "save joined")
    at_join = final_state(run, "joined.sav")
    wait_for(lambda: days() >= max(second + 70, a.days), "the visits after the join", max(600, 60 + a.days * 3), games)

    command(server, "pause")
    time.sleep(3)  # the clients have to reach the frame of the pause
    check_alive(games)
    lasted = days()
    command(server, "save final")
    states = {"server": final_state(run, "final.sav")}
    command(server, "quit")
    for number, game in enumerate((one, two), 1):
        states[f"client{number}"] = final_state(game.run, "autosave/netsave*.sav")
    for game in games:
        if hits := alarms(game):
            raise Failed(f"{game.run.name}: {hits[0]}")

    if not states["server"].get(PIECES):
        raise Failed("nothing is underground at the end, so nothing was checked")
    for name in ("client1", "client2"):
        if names := differences(states["server"], states[name]):
            raise Failed(f"{name} differs from the server in {names}")

    said = []
    for number, (game, visits) in enumerate(((one, first), (two, second_visits)), 1):
        for i in range(2):
            log = game.run / f"visit{i}.log"
            text = log.read_text(errors="replace") if log.exists() else ""
            if "underground: sent" not in text:
                raise Failed(f"client {number} built nothing in visit {i}, see {log}")
            said.append(text)
            answers = [line for line in text.splitlines() if "underground: " in line or "'free'" in line]
            if len(answers) != len(visits[i]):
                raise Failed(f"client {number}, visit {i}: {len(answers)} answers to {len(visits[i])} commands, see {log}")
            for line, answer in zip(visits[i], answers):
                # A platform or its removal that is refused was not sent, and a removal is refused where nothing was built.
                # With trains running a removal under one is refused too, except beside the line, where none goes.
                required = line == visits[i][0] if lines else "station " in line
                if required and "underground: sent" not in answer:
                    raise Failed(f"client {number}, visit {i}: '{line}' answered '{answer}', see {log}")
    if "'free' is not allowed in a network game" not in said[0]:
        raise Failed("'free' was not refused to a client")
    sent = sum(text.count("underground: sent") for text in said)
    on_line = sent - 6  # without the platforms beside the lines and the track beside them
    if lines and on_line < ON_LINE:
        raise Failed(f"only {on_line} commands on the trains' lines were sent, so little was checked")
    result = (f"{lasted} game days, the second client from day {second}, {sent} underground commands sent, 'free' "
              f"refused, underground pieces in both games, {len(states['server'])} chunks equal except "
              f"{', '.join(synccheck.IGNORED)} and the competitor timer in DATE")
    if not lines:
        return result
    if not at_join.get(VEHICLES) or not states["server"].get(VEHICLES):
        raise Failed("no train is underground at the join or at the end, so nothing was checked")
    good, trains = served(run / "save/final.sav")
    if not trains or good != trains:
        raise Failed(f"of {trains} trains only {good} loaded underground and earned, so nothing was checked")
    return f"{result}; {good} of {trains} trains loaded underground and earned"


def play_trains(a, games):
    scene = a.trains.with_suffix(".json")
    if scene.exists():
        return play(a, games, json.loads(scene.read_text()))
    run = bench.make_dir("usync-server", "saved")
    server = bench.Game(a.bin, run, ["-D", f"127.0.0.1:{a.port}", "-g", str(a.trains), "-d", "net=4,desync=2"])
    games.append(server)
    wait_for(server.mark, "start of the server", 180, games)
    start = game_date(server, games)
    days = lambda: (game_date(server, games) - start).days
    wait_for(lambda: days() >= a.days // 2, "the middle of the run", 60 + a.days * 3, games)

    one = client(a, "usync-client1", [], games, server)
    second = days()
    # The server saved its state for the joining client; what it held then is read from a save made now.
    command(server, "save joined")
    joined = final_state(run, "joined.sav")
    wait_for(lambda: days() >= a.days, "the last day", 60 + a.days * 3, games)

    command(server, "pause")
    time.sleep(3)  # the client has to reach the frame of the pause
    check_alive(games)
    lasted = days()
    command(server, "save final")
    states = {"server": final_state(run, "final.sav")}
    command(server, "quit")
    states["client1"] = final_state(one.run, "autosave/netsave*.sav")
    for game in games:
        if hits := alarms(game):
            raise Failed(f"{game.run.name}: {hits[0]}")

    for when, state in (("at the join", joined), ("at the end", states["server"])):
        if not state.get(PIECES) or not state.get(VEHICLES):
            raise Failed(f"no train is underground {when}, so nothing was checked")
    if joined["VEHS"] == states["server"]["VEHS"]:
        raise Failed("no vehicle moved after the join, so nothing was checked")
    if names := differences(states["server"], states["client1"]):
        raise Failed(f"client1 differs from the server in {names}")
    return (f"{lasted} game days, the client from day {second}, trains underground at the join and at the end, "
            f"{len(states['server'])} chunks equal except {', '.join(synccheck.IGNORED)} and the competitor timer in DATE")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--bin", type=pathlib.Path, default=bench.BUILD / "openttd")
    p.add_argument("--baseset", type=pathlib.Path, help="directory with OpenGFX")
    p.add_argument("--port", type=int, default=bench.PORT)
    p.add_argument("--save", type=pathlib.Path, help="this savegame in place of base-1024.sav")
    p.add_argument("--trains", type=pathlib.Path, help="a savegame with trains underground")
    p.add_argument("--days", type=int, default=30, help="least game days of the run")
    p.add_argument("--client-env", action="append", default=[], metavar="NAME=VALUE",
                   help="set in the clients only, to prove with a build that reads it that a difference is seen")
    a = p.parse_args()
    a.bin = a.bin.resolve()
    bench.BASESET = a.baseset or bench.BASESET
    bench.SETTINGS["network"]["server_port"] = a.port
    bench.WORK.mkdir(exist_ok=True)
    if not bench.free_port(a.port):
        sys.exit(f"port {a.port} is in use")
    if a.trains:
        a.trains = a.trains.resolve()
    elif a.save:
        a.save = a.save.resolve()
    else:
        a.save = bench.WORK / "base-1024.sav"
        if not a.save.exists():
            bench.make_base(a.bin, 1024, a.save, 900, "usync-base")

    games = []
    try:
        print(f"underground_sync OK: {play_trains(a, games) if a.trains else play(a, games)}", flush=True)
    except (Failed, TimeoutError) as e:
        print(f"underground_sync FAILED: {e}", flush=True)
        sys.exit(1)
    finally:
        for game in reversed(games):
            game.stop()


if __name__ == "__main__":
    main()
