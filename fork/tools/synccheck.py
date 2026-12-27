#!/usr/bin/env python3
"""Check that the players of a network game stay in step.

A server with a scripted company (fork/tools/synccheck_ai) and two clients, each its own process; the
second client joins when the company's vehicles already run. No client may report a desync, and at the
end, with the game paused, the states of all three must be equal chunk by chunk.

Usage: fork/tools/synccheck.py [--bin BIN] [--baseset DIR] [--port N] [--save FILE] [--long | --days N]
The quick run lasts 30 game days, about a minute; --long lasts two game years, about 25 minutes.
A missing base-1024.sav is generated. Exit status 1 if the check fails.
A map larger than 4096x4096 gets longer waits and a longer allowed lag by itself. The second client waits for the
vehicles and five days follow its join, so --days 6 lasts 20 game days, at 8192 about 9 minutes.
"""
import argparse
import datetime
import os
import pathlib
import re
import sys
import time

sys.dont_write_bytecode = True  # importing bench must not leave files in fork/tools
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bench
import chunks

AI = pathlib.Path(__file__).resolve().parent / "synccheck_ai"
QUICK_DAYS = 30
LONG_DAYS = 730
FINAL_STATE_TIME = 300  # s; compressing the state of an 8192 map takes half a minute on an idle computer
# Above this many tiles a game day under -d desync=2, where every tick checks all caches, takes 13 to 20 s at 8192,
# the waits run out and a client, slower than the server, is dropped at the default network.max_lag_time.
BIG_MAP_TILES = 4096 * 4096
BIG_WAIT_FACTOR = 10
BIG_MAX_LAG = 20000  # ticks; the server's default is 500
wait_factor = 1  # of every timeout of wait_for
IGNORED = {
    "GLOG": "the log of which builds touched the game",
    "AIPL": "the script of each company and its data; only the server runs scripts",
    "SRND": "the random generators of scripts; only the server draws from them",
}
# DATE holds the random state, so only these fields of it are left out: when the timer for a new computer
# competitor fires, only the server can start one, and so only the server restarts the timer (OnTick_Companies).
IGNORED_DATE_FIELDS = ("competitors_interval", "competitors_interval_elapsed", "competitors_interval_fired")
# What a client or the server writes when the game's own checks fail.
ALARMS = r"Sync error detected|sync_err|mismatch"
# The server's line for a client it removed, for lag or during the join.
DROPPED = r"Client #\d+ .*is dropped because"


def wait_for(condition, what, timeout, watch=()):
    end = time.time() + timeout * wait_factor
    while not (value := condition()):
        check_alive(watch)
        if time.time() > end:
            raise TimeoutError(f"{what} not seen")
        time.sleep(0.2)
    return value


class Failed(Exception):
    pass


def alarms(game):
    """The lines of one process that report a desync or a wrong cache."""
    hits = [text for _, text in list(game.lines) if re.search(ALARMS, text)]
    log = game.run / "save/autosave/commands-out.log"
    if log.exists():
        hits += [line for line in log.read_text(errors="replace").splitlines() if re.search(ALARMS, line)]
    return hits


def check_drops(games):
    """A dropped client stops short of the server's state, which must not read as a desync."""
    for game in games:
        if hit := game.find(DROPPED):
            raise Failed(f"the server dropped a client, so the states were not compared (this is no desync): "
                         f"{hit[1].string}")


def check_alive(games):
    check_drops(games)
    for game in games:
        if hits := alarms(game):
            raise Failed(f"{game.run.name}: {hits[0]}")
        if game.end is not None:
            raise Failed(f"{game.run.name} ended with status {game.status}, see {game.run}/stamped.log")


def command(server, line):
    server.proc.stdin.write(f"{line}\n".encode())
    server.proc.stdin.flush()


def game_date(server, watch):
    seen = len(server.lines)
    command(server, "getdate")

    def answer():
        for _, text in server.lines[seen:]:
            if hit := re.search(r"Date: (\d{4}-\d{2}-\d{2})", text):
                return datetime.date.fromisoformat(hit[1])
        return None

    return wait_for(answer, "the date", 30, watch)


def map_tiles(save):
    """The number of tiles of a savegame's map."""
    chunk = chunks.read(save, whole=("MAPS",), last="MAPS")["MAPS"]
    # A savegame from before the table format holds the two numbers alone.
    size = {"dim_x": chunk[:4], "dim_y": chunk[4:]} if len(chunk) == 8 else chunks.record(chunk)
    return int.from_bytes(size["dim_x"], "big") * int.from_bytes(size["dim_y"], "big")


def pauses(game):
    """The pause commands this process has run, each with the date of its frame."""
    log = game.run / "save/autosave/commands-out.log"
    lines = log.read_text(errors="replace").splitlines() if log.exists() else []
    return [line.partition("] ")[2] for line in lines if "] cmd: " in line and line.endswith("(CmdPause)")]


def pause(server, clients, games):
    """Pause the game and wait until every client has run the frame of the pause."""
    before = len(pauses(server))
    command(server, "pause")
    frame = wait_for(lambda: pauses(server)[before:], "the pause on the server", 30, games)[0]
    for client in clients:
        wait_for(lambda: frame in pauses(client), f"the pause on {client.run.name}", 120, games)


def running(server):
    """(buses, trains) of the scripted company as it last reported."""
    hit = server.find(r"SYNCBOT buses=(\d+) trains=(\d+)", last=True)
    return (int(hit[1][1]), int(hit[1][2])) if hit else (0, 0)


def join(a, number, server, others):
    """Start a client and wait until it plays."""
    run = bench.make_dir(f"sync-client{number}", "saved")
    env = {"LD_PRELOAD": str(bench.preload_lib()), "OTTD_BENCH_PACE_MS": "27"}
    seen = len(server.lines)
    client = bench.Game(a.bin, run, ["-n", f"127.0.0.1:{a.port}#255", "-v", "null:ticks=2000000000",
                                     "-d", "net=3,desync=2"], env=env)
    others.append(client)
    wait_for(lambda: any("status = ACTIVE" in text or "has joined the game" in text for _, text in server.lines[seen:]),
             f"client {number} in the game", 120, [server, *others])
    return client


def final_state(run, pattern):
    """The newest savegame of the pattern, once it can be read in full."""
    def read():
        files = sorted((run / "save").glob(pattern), key=lambda f: f.stat().st_mtime)
        try:
            return chunks.read(files[-1], whole=("DATE",)) if files else None
        except Exception:  # still being written
            return None

    return wait_for(read, f"the final state in {run}", FINAL_STATE_TIME)


def differences(server, client):
    """The chunks, and the fields of DATE, in which a client's state is not the server's."""
    fields = chunks.differing(chunks.record(server["DATE"]), chunks.record(client["DATE"]), IGNORED_DATE_FIELDS)
    return chunks.differing(server, client, {*IGNORED, "DATE"}) + [f"DATE.{name}" for name in fields]


def play(a, games):
    global wait_factor
    big = map_tiles(a.save) > BIG_MAP_TILES
    wait_factor = BIG_WAIT_FACTOR if big else 1
    run = bench.make_dir("sync-server", "saved", {"network.max_lag_time": BIG_MAX_LAG} if big else None)
    (run / "ai").mkdir()
    (run / "ai/syncbot").symlink_to(AI)
    server = bench.Game(a.bin, run, ["-D", f"127.0.0.1:{a.port}", "-g", str(a.save), "-d", "net=4,desync=2,script=5"])
    games.append(server)
    wait_for(server.mark, "start of the server", 120, games)
    command(server, "setting difficulty.infinite_money true")
    command(server, "start_ai SyncBot")
    clients = []
    clients.append(join(a, 1, server, games))
    start = game_date(server, games)
    days = lambda: (game_date(server, games) - start).days

    def vehicles_after(share):
        return days() >= a.days * share and all(running(server))

    wait_for(lambda: vehicles_after(1 / 3), "buses and trains of the scripted company", 120 + a.days * 3, games)
    clients.append(join(a, 2, server, games))
    joined = days()
    wait_for(lambda: days() >= max(a.days, joined + 5), "the last day", 120 + a.days * 3, games)

    pause(server, clients, games)
    check_alive(games)
    end = game_date(server, games)
    buses, trains = running(server)
    command(server, "save final")
    states = {"server": final_state(run, "final.sav")}
    command(server, "quit")
    # Each client saves what it has when the server goes.
    for number, client in enumerate(clients, 1):
        states[f"client{number}"] = final_state(client.run, "autosave/netsave*.sav")
    check_drops(games)
    for game in games:
        if hits := alarms(game):
            raise Failed(f"{game.run.name}: {hits[0]}")

    for name in ("client1", "client2"):
        if names := differences(states["server"], states[name]):
            raise Failed(f"{name} differs from the server in {names}")
    return (f"{(end - start).days} game days to {end}, the second client from day {joined}, "
            f"{buses} buses and {trains} trains, {len(states['server'])} chunks equal except {', '.join(IGNORED)} "
            f"and the competitor timer in DATE")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--bin", type=pathlib.Path, default=bench.BUILD / "openttd")
    p.add_argument("--baseset", type=pathlib.Path, help="directory with OpenGFX")
    p.add_argument("--port", type=int, default=bench.PORT)
    p.add_argument("--save", type=pathlib.Path, help="this savegame in place of base-1024.sav")
    p.add_argument("--long", action="store_true", help=f"{LONG_DAYS} game days in place of {QUICK_DAYS}")
    p.add_argument("--days", type=int, help="overrides --long")
    a = p.parse_args()
    a.bin = a.bin.resolve()
    a.days = a.days or (LONG_DAYS if a.long else QUICK_DAYS)
    bench.BASESET = a.baseset or bench.BASESET
    bench.SETTINGS["network"]["server_port"] = a.port
    bench.WORK.mkdir(exist_ok=True)
    if not bench.free_port(a.port):
        sys.exit(f"port {a.port} is in use")
    if a.save:
        a.save = a.save.resolve()
    else:
        a.save = bench.WORK / "base-1024.sav"
        if not a.save.exists():
            bench.make_base(a.bin, 1024, a.save, 900, "sync-base")

    games = []
    try:
        print(f"synccheck OK: {play(a, games)}", flush=True)
    except (Failed, TimeoutError) as e:
        print(f"synccheck FAILED: {e}", flush=True)
        sys.exit(1)
    finally:
        for game in reversed(games):
            game.stop()


if __name__ == "__main__":
    main()
