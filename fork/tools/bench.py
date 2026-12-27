#!/usr/bin/env python3
"""Measurements for large maps: generation, simulation, profile, saving, joining.

  bench.py gen    --size 4096            world generation: wall time, peak RSS; keeps base-<size>.sav (step 1)
  bench.py sim    --size 4096            unthrottled ticks per second (step 2)
  bench.py prof   --size 4096            share of the parts of a tick, by CPU sampling (step 2)
  bench.py save   --size 4096            size, dump, compression and load time per savegame format (step 3)
  bench.py join   --size 4096 [--rate-mbit 50] [--direct]   joining over loopback (step 4)
  bench.py calc                          transfer times at 10, 50 and 100 Mbit/s for the saved files, a calculation
  bench.py selftest                      the parts that need no game binary

Paths come from options or the environment: --bin (default <tree>/build/openttd), --baseset DIR or
OPENTTD_BASESET (a directory with OpenGFX, default <tree>/build/baseset), OPENTTD_BENCH_WORK (default
<tree>/build-bench), --port. The loop times of sim need a binary of this fork (null video driver).

Every command takes --bin. gen must run before the others of its size.
sim, prof, save and join also take --save FILE.sav instead of --size: any savegame, such as a real game of a user.
Its size is read by loading it once. --content DIR gives its newgrf, ai, game and content_download directories.
Results are printed and appended to <work>/results.jsonl. Each run has its own directory, which is
also its config directory, HOME and XDG home, so the user's own configuration is never read or written.

How time is taken: the game logs to stderr and each line is stamped here on arrival; the end of generation
and of loading is the modification time of a file that scripts/game_start.scr makes the game close at
that moment; the end of compression is the modification time of the savegame.
"""
import argparse
import collections
import contextlib
import json
import os
import pathlib
import queue
import re
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import threading
import time

TOOLS = pathlib.Path(__file__).resolve().parent
TREE = TOOLS.parent.parent
BUILD = TREE / "build"
BASESET = pathlib.Path(os.environ.get("OPENTTD_BASESET", BUILD / "baseset"))
WORK = pathlib.Path(os.environ.get("OPENTTD_BENCH_WORK", TREE / "build-bench"))
MARK = os.environ.get("OPENTTD_BENCH_MARK", f"bench.py {TREE}")
SEED = 20261223
PORT = 23979
FORMATS = ["none", "lzo", "zlib:1", "zlib:6", "lzma:0", "lzma:2"]
MIB = 1 << 20
TICK = 0.027
CONTENT = None  # set by --content

# Every setting that shapes the world or the load is fixed here, also where it equals the default.
SETTINGS = {
    "misc": {"savegame_format": "lzma:2", "fullscreen": "false"},
    "gui": {"autosave_interval": 0, "autosave_on_exit": "false", "autosave_on_network_disconnect": "false",
            "threaded_saves": "false", "pause_on_newgame": "false"},
    "difficulty": {"max_no_competitors": 0, "number_towns": 2, "industry_density": 4, "terrain_type": 1,
                   "quantity_sea_lakes": 0, "disasters": "false"},
    "game_creation": {"starting_year": 1950, "landscape": "temperate", "land_generator": 1, "tgen_smoothness": 1,
                      "variety": 0, "amount_of_rivers": 2, "town_name": "english"},
    "construction": {"extra_tree_placement": 2, "freeform_edges": "true", "map_height_limit": 0},
    "network": {"server_port": PORT, "server_game_type": "local", "min_active_clients": 0, "pause_on_join": "true",
                "reload_cfg": "false"},
}


def free_port(port):
    with socket.socket() as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        return s.connect_ex(("127.0.0.1", port)) != 0


def make_dir(name, size, overrides=None, script=("script mark.log", "echo started", "script")):
    run = WORK / name
    if run.exists():
        shutil.rmtree(run)
    (run / "scripts").mkdir(parents=True)
    (run / "baseset").mkdir()
    (run / "scripts/game_start.scr").write_text("\n".join(script) + "\n")
    graphics = [*BASESET.glob("ogfx*.grf"), BASESET / "opengfx.obg"]
    if len(graphics) < 2 or not graphics[-1].exists():
        sys.exit(f"no OpenGFX in {BASESET}: give --baseset or OPENTTD_BASESET")
    for f in graphics:
        (run / "baseset" / f.name).symlink_to(f.resolve())
    for sub in ("newgrf", "ai", "game", "content_download"):
        if CONTENT and (CONTENT / sub).is_dir():
            (run / sub).symlink_to((CONTENT / sub).resolve())
    cfg = {k: dict(v) for k, v in SETTINGS.items()}
    bits = size.bit_length() - 1 if isinstance(size, int) else 8  # a loaded savegame brings its own size
    cfg["game_creation"].update(map_x=bits, map_y=bits)
    for key, value in (overrides or {}).items():
        group, item = key.split(".")
        cfg[group][item] = value
    text = "".join(f"[{g}]\n" + "".join(f"{k} = {v}\n" for k, v in items.items()) + "\n" for g, items in cfg.items())
    version = "[version]\nini_version = 8\n\n"
    (run / "openttd.cfg").write_text(version + text)
    (run / "private.cfg").write_text(version + "[network]\nclient_name = bench\nserver_name = bench\n"
                                     "participate_survey = no\nuse_relay_service = never\n")
    return run


class Game:
    """One game process, with stamped log lines and its peak memory. Marked, and always stopped on exit."""

    def __init__(self, binary, run, args, env=None):
        self.run, self.lines, self.cond = run, [], threading.Condition()
        full = {"PATH": os.environ["PATH"], "LANG": "C.UTF-8", "HOME": str(run), "XDG_DATA_HOME": str(run / "xdg"),
                "XDG_CONFIG_HOME": str(run / "xdgc"), "OTTD_BENCH_MARK": MARK, **(env or {})}
        self.start = time.time()
        self.proc = subprocess.Popen([str(binary), "-c", "openttd.cfg", "-x", "-s", "null", "-m", "null", *args],
                                     cwd=run, env=full, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, start_new_session=True)
        (run / "PID").write_text(f"{self.proc.pid}\n{MARK}\n")
        self.end = self.rss = self.status = None
        self.log = open(run / "stamped.log", "w")
        self.readers = [threading.Thread(target=self._read, args=(s,), daemon=True)
                        for s in (self.proc.stdout, self.proc.stderr)]
        for t in self.readers:
            t.start()
        self.waiter = threading.Thread(target=self._wait, daemon=True)
        self.waiter.start()

    def _read(self, stream):
        for raw in stream:
            now, text = time.time(), raw.decode(errors="replace").rstrip()
            with self.cond:
                self.lines.append((now, text))
                self.log.write(f"{now:.3f} {text}\n")
                self.cond.notify_all()

    def _wait(self):
        _, status, usage = os.wait4(self.proc.pid, 0)
        with self.cond:
            self.end, self.rss, self.cpu = time.time(), usage.ru_maxrss * 1024, usage.ru_utime + usage.ru_stime
            self.status = self.proc.returncode = os.waitstatus_to_exitcode(status)
            self.cond.notify_all()

    def find(self, pattern, last=False):
        hits = [(t, m) for t, text in list(self.lines) if (m := re.search(pattern, text))]
        return (hits[-1] if last else hits[0]) if hits else None

    def finish(self, timeout):
        self.waiter.join(timeout)
        if self.end is None:
            raise TimeoutError(f"no exit after {timeout} s, see {self.run}/stamped.log")
        for t in self.readers:
            t.join(10)
        self.log.flush()
        if self.status != 0:
            tail = "\n".join(text for _, text in self.lines[-15:])
            raise RuntimeError(f"exit status {self.status} in {self.run}\n{tail}")
        return self

    def mark(self):
        f = self.run / "mark.log"
        if not f.exists() or "started" not in f.read_text():
            return None
        return f.stat().st_mtime

    def stop(self, sig=signal.SIGTERM):
        if self.end is None:
            with contextlib.suppress(ProcessLookupError):
                os.killpg(self.proc.pid, sig)
            self.waiter.join(20)
        if self.end is None:
            with contextlib.suppress(ProcessLookupError):
                os.killpg(self.proc.pid, signal.SIGKILL)
            self.waiter.join(20)
        for t in self.readers:
            t.join(5)
        self.log.close()


@contextlib.contextmanager
def game(*args, **kwargs):
    g = Game(*args, **kwargs)
    try:
        yield g
    finally:
        g.stop()


def report(kind, a, **values):
    row = {"kind": kind, "size": a.size, "bin": bin_name(a), **values}
    if a.save:
        row["save"] = a.save.name
    row = {k: round(v, 3) if isinstance(v, float) else v for k, v in row.items()}
    print(json.dumps(row), flush=True)
    WORK.mkdir(exist_ok=True)
    with open(WORK / "results.jsonl", "a") as f:
        f.write(json.dumps({"time": time.strftime("%F %T"), **row}) + "\n")
    return row


def bin_name(a):
    """fork for <tree>/build, <suffix> for <tree>/build-<suffix>, reference for a binary outside the tree."""
    if TREE not in a.bin.parents:
        return "reference"
    return "fork" if a.bin.parent == BUILD else a.bin.parent.name.removeprefix("build-")


def probe_save(a):
    """Load the savegame once: its map size, and what the game says about missing content."""
    run = make_dir("probe", 1024)
    with game(a.bin, run, ["-g", str(a.save), "-v", "null:ticks=1", "-d", "map=1,grf=1"]) as g:
        g.finish(a.timeout)
        hit = require(g.find(r"Allocating map of size (\d+)x(\d+)", last=True), "map size", run)
        require(g.mark(), "start of the game", run)
        for _, text in g.lines:
            if "dbg: [map" not in text and not re.search(r"Loaded GRFv8 set (FFFFFFFE|FF4F5401)|Using the OpenGFX|Scan", text):
                print("probe:", text)
    a.x, a.y = int(hit[1].group(1)), int(hit[1].group(2))
    a.size = f"{a.x}x{a.y}"


def base_save(a):
    if a.save:
        return a.save
    f = WORK / f"base-{a.size}.sav"
    if not f.exists():
        sys.exit(f"{f} is missing: run gen for this size first")
    return f


def require(value, what, run):
    if value is None:
        raise RuntimeError(f"{what} not seen, see {run}/stamped.log")
    return value


def tag(a):
    stem = "save-" + re.sub(r"\W+", "_", a.save.stem)[:40] if a.save else a.size
    return f"{stem}-{bin_name(a)}"


def gen(a):
    # First run without saving, so that the peak memory is that of generation alone.
    run = make_dir(f"gen-{tag(a)}", a.size)
    with game(a.bin, run, ["-g", "-G", str(SEED), "-v", "null:ticks=1", "-d", "map=1"]) as g:
        g.finish(a.timeout)
        begin = require(g.find(rf"Allocating map of size {a.size}x{a.size}", last=True), "map allocation", run)[0]
        done = require(g.mark(), "end of generation", run)
        report("gen", a, gen_s=done - begin, whole_process_s=g.end - g.start, peak_rss_mib=g.rss / MIB)
    base = WORK / f"base-{a.size}.sav"
    if a.keep_base and base.exists():
        return
    make_base(a.bin, a.size, base, a.timeout, f"base-{tag(a)}")
    print(f"{base} {base.stat().st_size / MIB:.1f} MiB")


def make_base(binary, size, base, timeout, name):
    """Generate the world of this size and keep its savegame as base."""
    run = make_dir(name, size, script=("save base",))
    with game(binary, run, ["-g", "-G", str(SEED), "-v", "null:ticks=1", "-d", "sl=1"]) as g:
        g.finish(timeout)
    shutil.move(run / "save/base.sav", base)


# A savegame made while the game was paused must run as well.
RUNNING = ("script mark.log", "echo started", "script", "unpause")


def check_running(g):
    if g.find(r"error state|cannot be unpaused"):
        raise RuntimeError(f"the game is paused, so nothing was measured, see {g.run}/stamped.log")


def sim(a):
    # The time after the start of the game holds the ticks and the shutdown; the run with few ticks removes the latter.
    base, few = base_save(a), 1
    for repeat in range(a.repeat):
        spent = {}
        for ticks in (few, few + a.ticks):
            run = make_dir(f"sim-{tag(a)}-{ticks}", a.size, script=RUNNING)
            env = {"OTTD_BENCH_TICKS_OUT": str(run / "ticks.txt")}  # only a binary of this fork knows it
            with game(a.bin, run, ["-g", str(base), "-v", f"null:ticks={ticks}"], env=env) as g:
                g.finish(a.timeout)
                check_running(g)
                spent[ticks] = g.end - require(g.mark(), "end of loading", run)
                rss = g.rss
        seconds = spent[few + a.ticks] - spent[few]
        extra = {}
        if (run / "ticks.txt").exists():
            # The first loops switch from the menu to the game and so hold the loading.
            ms = sorted(float(x) / 1000 for x in (run / "ticks.txt").read_text().split()[5:])
            extra = {"loop_median_ms": statistics.median(ms), "loop_p99_ms": ms[int(len(ms) * 0.99)], "loop_max_ms": ms[-1],
                     "loops_over_27ms": sum(x > 27 for x in ms)}
        report("sim", a, repeat=repeat, ticks=a.ticks, seconds=seconds, ticks_per_s=a.ticks / seconds,
               ms_per_tick=1000 * seconds / a.ticks, share_of_27ms=seconds / a.ticks / TICK, peak_rss_mib=rss / MIB, **extra)


def preload_lib():
    lib, src = WORK / "preload.so", TOOLS / "preload.c"
    WORK.mkdir(exist_ok=True)
    if not lib.exists() or lib.stat().st_mtime < src.stat().st_mtime:
        subprocess.run(["gcc", "-O2", "-shared", "-fPIC", "-o", lib, src, "-ldl"], check=True)
    return lib


PARTS = ["RunTileLoop", "CallVehicleTicks", "OnTick_Town", "OnTick_Trees", "OnTick_Station", "OnTick_Industry",
         "OnTick_Companies", "OnTick_LinkGraph", "AnimateAnimatedTiles", "TimerManager", "AI::GameLoop",
         "Game::GameLoop", "CallWindowGameTickEvent", "UpdateLandscapingLimits", "CheckCaches"]


def classify(stacks):
    """Count samples per part of StateGameLoop. A stack is a list of function names, innermost first."""
    parts, tiles, leaves = collections.Counter(), collections.Counter(), collections.Counter()
    for stack in stacks:
        outer = [f.replace("(anonymous namespace)::", "") for f in stack[::-1]]
        at = next((i for i, f in enumerate(outer) if f.startswith("StateGameLoop")), None)
        if at is None:
            parts["(outside the simulation: windows, loading)"] += 1
            continue
        inner = outer[at + 1:]
        hit = next(((i, p) for i, f in enumerate(inner) for p in PARTS if p in f), None)
        parts[hit[1] if hit else "StateGameLoop itself"] += 1
        leaves[outer[-1].split("(")[0] or outer[-1]] += 1
        if hit and hit[1] == "RunTileLoop":
            # What is not in a tile type's function is the loop itself, mostly waiting for the tile's memory.
            tiles[next((f.split("(")[0] for f in inner[hit[0]:] if f.startswith("TileLoop")), "RunTileLoop itself")] += 1
    return parts, tiles, leaves


def read_stacks(binary, path):
    with open(path) as f:
        head = f.readline().split()
        base, raw = int(head[1], 16), [[int(x, 16) for x in line.split()] for line in f]
    span = binary.stat().st_size + (1 << 32)
    # Frames 0 and 1 are the handler and the signal trampoline; every caller's address is a return address.
    stacks = [[pc - base - (0 if i == 0 else 1) for i, pc in enumerate(s[2:])] for s in raw if len(s) > 2]
    addrs = sorted({pc for s in stacks for pc in s if 0 <= pc < span})
    # addr2line needs over a minute for a new list, so its answers are kept per binary.
    stat = binary.stat()
    store = WORK / f"names-{stat.st_size}-{int(stat.st_mtime)}.json"
    names = {int(k): v for k, v in json.loads(store.read_text()).items()} if store.exists() else {}
    out = []
    if todo := [pc for pc in addrs if pc not in names]:
        out = subprocess.run(["addr2line", "-a", "-f", "-i", "-C", "-e", binary], input="\n".join(map(hex, todo)),
                             capture_output=True, text=True, check=True).stdout.splitlines()
    current, i = None, 0
    while i < len(out):
        if re.fullmatch(r"0x[0-9a-f]+", out[i]):
            current = names.setdefault(int(out[i], 16), [])
            i += 1
        else:
            current.append(out[i])  # function; the next line is file:line
            i += 2
    store.write_text(json.dumps(names))
    return head, [[n for pc in s for n in names.get(pc, ["(library)"])] for s in stacks]


def prof(a):
    base = base_save(a)
    run = make_dir(f"prof-{tag(a)}", a.size, script=RUNNING)
    env = {"LD_PRELOAD": str(preload_lib()), "OTTD_BENCH_PROF_OUT": str(run / "prof.txt")}
    with game(a.bin, run, ["-g", str(base), "-v", f"null:ticks={a.ticks}"], env=env) as g:
        g.finish(a.timeout)
        check_running(g)
    head, stacks = read_stacks(a.bin, run / "prof.txt")
    parts, tiles, leaves = classify(stacks)
    outside = parts.pop("(outside the simulation: windows, loading)", 0)
    total = sum(parts.values())

    def shares(counter, n=12):
        return {k: round(100 * v / total, 1) for k, v in counter.most_common(n)}
    report("prof", a, ticks=a.ticks, samples_in_simulation=total, samples_outside=outside, dropped=int(head[5]),
           parts_pct=shares(parts), tile_loop_pct=shares(tiles), leaf_functions_pct=shares(leaves))


def save(a):
    base = base_save(a)
    for fmt in a.formats.split(","):
        name = f"save-{tag(a)}-{fmt.replace(':', '')}"
        run = make_dir(name, a.size, {"misc.savegame_format": fmt},
                       script=("script mark.log", "echo started", "script", "save out"))
        with game(a.bin, run, ["-g", str(base), "-v", "null:ticks=1", "-d", "sl=2"]) as g:
            g.finish(a.timeout)
            out = run / "save/out.sav"
            tag4 = open(out, "rb").read(4).decode()
            expect = {"none": "OTTN", "lzo": "OTTD", "zlib": "OTTZ", "lzma": "OTTX"}[fmt.split(":")[0]]
            if tag4 != expect:
                raise RuntimeError(f"{fmt} is not available in this build: the file is {tag4}")
            first = require(g.find(r"Saving chunk"), "dump", run)[0]
            last = g.find(r"Saving chunk", last=True)[0]
            written, size, rss = out.stat().st_mtime, out.stat().st_size, g.rss
        run2 = make_dir(name + "-load", a.size)
        with game(a.bin, run2, ["-g", str(out), "-v", "null:ticks=1", "-d", "sl=2"]) as g:
            g.finish(a.timeout)
            done = require(g.mark(), "end of loading", run2)
            begin = [t for t, text in g.lines if "Loading savegame version" in text and t < done][-1]
            chunks = [t for t, text in g.lines if "Loading chunk" in text and t < done][-1]
            rss_load = g.rss
        report("save", a, format=fmt, size_mib=size / MIB, dump_s=last - first, compress_write_s=written - last,
               load_s=done - begin, load_chunks_s=chunks - begin, load_after_s=done - chunks,
               save_peak_rss_mib=rss / MIB, load_peak_rss_mib=rss_load / MIB)
        kept = WORK / f"saved-{tag(a)}-{fmt.replace(':', '')}.sav"
        shutil.move(out, kept) if a.keep else out.unlink()


class Proxy:
    """Relays the one game connection, notes when each server packet is complete, and can limit the rate
    and delay what it relays, as a long way between the two computers does.

    The packet length is sent in the clear (2 bytes, little endian) also when the rest is encrypted.
    """

    def __init__(self, listen, target, rate_mbit=0, rtt_ms=0):
        self.rate, self.packets, self.target = rate_mbit * 1e6 / 8, [], target
        self.delay = rtt_ms / 2000  # seconds in each direction
        self.sock = socket.create_server(("127.0.0.1", listen))
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        with contextlib.suppress(OSError):
            client, _ = self.sock.accept()
            server = socket.socket()
            if self.rate:
                server.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
                client.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 65536)
            server.connect(("127.0.0.1", self.target))
            for s in (client, server):
                s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            threading.Thread(target=self._pump, args=(client, server, False), daemon=True).start()
            self._pump(server, client, True)

    def _pump(self, src, dst, count):
        need, head = 0, b""
        with contextlib.suppress(OSError):
            for data in self._delayed(self._receive(src, count)):
                dst.sendall(data)
                if not count:
                    continue
                now, pos = time.time(), 0
                while pos < len(data):
                    if need == 0:
                        take = data[pos:pos + 2 - len(head)]
                        head += take
                        pos += len(take)
                        if len(head) == 2:
                            size = int.from_bytes(head, "little")
                            need, head = size - 2, b""
                    else:
                        step = min(need, len(data) - pos)
                        need -= step
                        pos += step
                        if need == 0:
                            self.packets.append((now, size))
        for s in (src, dst):
            with contextlib.suppress(OSError):
                s.shutdown(socket.SHUT_RDWR)

    def _receive(self, src, limited):
        """What arrives from src, no faster than the rate if it is the limited direction."""
        due = time.monotonic()
        while data := src.recv(16384 if self.rate else 262144):
            if limited and self.rate:
                due = max(due, time.monotonic()) + len(data) / self.rate
                time.sleep(max(0, due - time.monotonic()))
            yield data

    def _delayed(self, chunks):
        """The chunks, each half a round trip after it arrived. Reading goes on while they wait."""
        if not self.delay:
            yield from chunks
            return
        waiting = queue.SimpleQueue()

        def read():
            with contextlib.suppress(OSError):
                for data in chunks:
                    waiting.put((time.monotonic() + self.delay, data))
            waiting.put((0, b""))

        threading.Thread(target=read, daemon=True).start()
        while (item := waiting.get())[1]:
            time.sleep(max(0, item[0] - time.monotonic()))
            yield item[1]

    def close(self):
        self.sock.close()


def memory_estimate(tiles, saved, uncompressed):
    """Bytes for server and client: 12 bytes per tile in memory and in the dump, plus the queued savegame and the rest."""
    other = 500 * MIB + tiles * 2
    server = 12 * tiles + 12 * tiles + saved + other
    client = 12 * tiles + saved * 1.1 + other
    return server, client


CLIENT_STEPS = [
    ("join request", r"Client::SendJoin\(\)"), ("client authorised", r"Client::status = AUTHORIZED"),
    ("map requested", r"Client::SendGetMap\(\)"), ("map begin", r"Client::ReceiveServerMapBegin"),
    ("map size (compression finished)", r"Client::ReceiveServerMapSize"),
    ("last map packet", r"Client::ReceiveServerMapDone"), ("client loaded", r"Client::SendMapOk\(\)"),
    ("first ack", r"Client::SendAck\(\)"), ("server error", r"Client::ReceiveServerError\(\): error=(.*)"),
    ("client closed", r"Closed client connection"),
]
SERVER_STEPS = [
    ("server starts dump", r"Saving chunk"), ("server ends dump", None), ("server queued last packet", r"SendMap\(\): last_packet"),
    ("client active", r"client\[\d+\] status = ACTIVE"), ("server drops client", r"Client #.* is dropped because.*"),
    ("server closed connection", r"Client #\d+ closed connection"),
]


def join(a):
    source = base_save(a)
    est = memory_estimate(a.x * a.y, source.stat().st_size * (8 if a.format == "none" else 1.5), a.format == "none")
    limit = int(pathlib.Path("/sys/fs/cgroup/memory.max").read_text().replace("max", str(1 << 62)))
    print(f"memory estimate: server {est[0] / MIB:.0f} MiB, client {est[1] / MIB:.0f} MiB, limit {limit / MIB:.0f} MiB")
    if sum(est) > 0.85 * limit:
        sys.exit("refused: the two processes would not fit")
    for p in (PORT, PORT + 1):
        if not free_port(p):
            sys.exit(f"port {p} is in use; not stopping the owner on a guess")
    over = {"misc.savegame_format": a.format, "gui.threaded_saves": "true", "network.pause_on_join": a.pause_on_join}
    over |= dict(item.split("=", 1) for item in a.set)
    name = f"join-{tag(a)}-{a.format.replace(':', '')}-{'direct' if a.direct else a.rate_mbit or 'proxy'}"
    if a.pause_on_join != "true":
        name += "-nopause"
    if a.save_first:
        name += "-savefirst"
    if a.set:
        name += "-" + re.sub(r"\W+", "_", "_".join(item.split("=", 1)[1] for item in a.set))
    srun, crun = make_dir(name + "-server", a.size, over), make_dir(name + "-client", a.size)
    proxy = None
    try:
        with game(a.bin, srun, ["-D", f"127.0.0.1:{PORT}", "-g", str(source), "-d", "net=9,sl=2"]) as server:
            deadline = time.time() + a.timeout
            while server.mark() is None:
                if time.time() > deadline or server.end is not None:
                    raise RuntimeError(f"server did not start, see {srun}/stamped.log")
                time.sleep(0.2)
            time.sleep(3)
            if not a.direct:
                proxy = Proxy(PORT + 1, PORT, a.rate_mbit, a.rtt_ms)
            env = {} if a.unpaced else {"LD_PRELOAD": str(preload_lib()), "OTTD_BENCH_PACE_MS": "27"}
            port = PORT if a.direct else PORT + 1
            before = len(server.lines)
            if a.save_first:  # as an autosave that starts just before somebody joins
                server.proc.stdin.write(b"save first\n")
                server.proc.stdin.flush()
                while not server.find(r"successfully saved"):  # printed at the end of the dump; a thread compresses
                    time.sleep(0.05)
                before = len(server.lines)
            with game(a.bin, crun, ["-n", f"127.0.0.1:{port}#255", "-v", "null:ticks=2000000000", "-d", "net=9,sl=2"],
                      env=env) as client:
                until = time.time() + a.timeout
                while time.time() < until and client.end is None and server.end is None:
                    if client.find(r"Closed client connection") or server.find(r"Client #\d+ closed connection"):
                        # What the player sees may come later than the server's decision, or never.
                        patience = time.time() + 30
                        while time.time() < patience and client.end is None and not client.find(r"Closed client connection"):
                            time.sleep(0.1)
                        time.sleep(1)
                        break
                    if server.find(r"client\[\d+\] status = ACTIVE"):
                        time.sleep(a.hold)
                        break
                    time.sleep(0.1)
                stopped = time.time()
                still = client.end is None and not server.find(r"Client #\d+ closed connection")
                over_time = time.time() >= until
            with contextlib.suppress(OSError):
                server.proc.stdin.write(b"exit\n")
                server.proc.stdin.flush()
            server.waiter.join(60)
        server.lines = server.lines[before:]
    finally:
        if proxy:
            proxy.close()

    zero = require(client.find(CLIENT_STEPS[0][1]), "join request", crun)[0]
    steps = {}
    for label, pattern in CLIENT_STEPS:
        if hit := client.find(pattern):
            steps[label + (f": {hit[1].group(1)}" if hit[1].groups() else "")] = hit[0]
    saving = [t for t, text in server.lines if "Saving chunk" in text]
    if saving:
        steps["server starts dump"], steps["server ends dump"] = saving[0], saving[-1]
    for label, pattern in SERVER_STEPS[2:]:
        if hit := server.find(pattern):
            steps[f"{label}: {hit[1].group(0)}" if "drops" in label else label] = hit[0]
    steps = {k: t for k, t in steps.items() if t <= stopped}  # later ones come from ending the run
    active = "client active" in steps
    values = {}
    if proxy:
        begin, loaded = steps.get("map begin"), steps.get("last map packet", float("inf"))
        # The client counts silence from its authorisation; while it loads the map it does not count.
        since = steps.get("client authorised", zero)
        times = [since] + [t for t, _ in proxy.packets if t > since]
        stop = steps.get("client closed", steps.get("server closed connection", times[-1]))
        before_load = [t for t in times if t <= loaded + 0.05] + ([stop] if loaded == float("inf") else [])
        gaps = [(y - x, x - zero) for x, y in zip(before_load, before_load[1:])]
        if gaps:
            values.update(longest_silence_s=max(gaps)[0], longest_silence_from_s=max(gaps)[1],
                          silences_over_1s=[[round(g, 2), round(at, 2)] for g, at in gaps if g > 1])
        data = [(t, n) for t, n in proxy.packets if n > 1500 and begin and t >= begin - 0.05]
        if data:
            steps["first full map packet"] = data[0][0]
            values.update(map_mib=sum(n for _, n in data) / MIB, transfer_s=data[-1][0] - data[0][0])
    if a.save_first:
        values["save_first"] = True
    timeline = {k: round(v - zero, 3) for k, v in sorted(steps.items(), key=lambda kv: kv[1])}
    report("join", a, format=a.format, settings=",".join(a.set) or "default", rate_mbit=a.rate_mbit or "unlimited", rtt_ms=a.rtt_ms,
           way="direct" if a.direct else "proxy", paced_client=not a.unpaced, pause_on_join=a.pause_on_join,
           joined=active, still_connected_after_hold=still and active, gave_up_waiting=over_time, timeline=timeline,
           server_peak_rss_mib=(server.rss or 0) / MIB, client_peak_rss_mib=(client.rss or 0) / MIB, **values)
    for p in (PORT, PORT + 1):
        print(f"port {p} free: {free_port(p)}")


def calc(_):
    rows = [json.loads(x) for x in (WORK / "results.jsonl").read_text().splitlines()]
    print("CALCULATED, not measured: payload bits / line rate, without protocol overhead or slow start")
    for r in rows:
        if r["kind"] == "save":
            times = ", ".join(f"{m} Mbit/s {r['size_mib'] * MIB * 8 / (m * 1e6):.1f} s" for m in (10, 50, 100))
            print(f"{r['size']} {r['bin']} {r['format']}: {r['size_mib']} MiB: {times}")


def selftest(_):
    run = make_dir("selftest", 8192, {"network.max_init_time": 32000})
    text = (run / "openttd.cfg").read_text()
    assert "map_x = 13" in text and "max_init_time = 32000" in text and "max_init_time" not in SETTINGS["network"]
    parts, tiles, leaves = classify([
        ["Leaf(int)", "TileLoop_Water(TileIndex)", "RunTileLoop()", "StateGameLoop()", "GameLoop()", "main"],
        ["RunTileLoop()", "StateGameLoop()", "main"], ["GrowTown(Town*)", "OnTick_Town()", "CallLandscapeTick()", "StateGameLoop()"],
        ["DrawWindow", "UpdateWindows()", "main"]])
    assert parts == {"RunTileLoop": 2, "OnTick_Town": 1, "(outside the simulation: windows, loading)": 1}, parts
    assert tiles == {"TileLoop_Water": 1, "RunTileLoop itself": 1} and leaves["Leaf"] == 1
    # The proxy against a server that sends packets of a known size with a known pause.
    with socket.create_server(("127.0.0.1", 0)) as srv:
        port = srv.getsockname()[1]
        sizes, listen = [40000, 3, 2000, 32767] * 5, PORT + 1

        def serve():
            c, _ = srv.accept()
            for i, n in enumerate(sizes):
                if i == 10:
                    time.sleep(1.5)
                c.sendall(n.to_bytes(2, "little") + b"x" * (n - 2))
            c.close()
        threading.Thread(target=serve, daemon=True).start()
        proxy = Proxy(listen, port, 20)
        begin, got = time.time(), 0
        with socket.create_connection(("127.0.0.1", listen)) as c:
            while d := c.recv(65536):
                got += len(d)
        took = time.time() - begin
        time.sleep(0.2)
        proxy.close()
    assert got == sum(sizes) and [n for _, n in proxy.packets] == sizes, (got, sum(sizes))
    stamps = [t for t, _ in proxy.packets]
    gap = max(y - x for x, y in zip(stamps, stamps[1:]))
    expected = sum(sizes) * 8 / 20e6 + 1.5
    assert 1.4 < gap < 1.7 and expected * 0.9 < took < expected * 1.2, (gap, took, expected)
    shutil.rmtree(run)
    print(f"selftest OK: longest gap {gap:.2f} s of 1.5 s sent, {took:.2f} s for {expected:.2f} s at 20 Mbit/s")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("command", choices=["gen", "sim", "prof", "save", "join", "calc", "selftest"])
    p.add_argument("--size", type=int, default=1024, choices=[1024, 2048, 4096, 8192])
    p.add_argument("--bin", type=pathlib.Path, default=BUILD / "openttd")
    p.add_argument("--baseset", type=pathlib.Path, help="directory with OpenGFX")
    p.add_argument("--port", type=int, help="join: the server's port; the proxy takes the next one")
    p.add_argument("--timeout", type=float, default=1800)
    p.add_argument("--keep-base", action="store_true", help="gen: keep an existing base save, as for the control run")
    p.add_argument("--ticks", type=int, default=4440, help="sim, prof: 4440 ticks are two economy months")
    p.add_argument("--repeat", type=int, default=3)
    p.add_argument("--formats", default=",".join(FORMATS))
    p.add_argument("--keep", action="store_true", help="save: keep the files")
    p.add_argument("--save", type=pathlib.Path, help="sim, prof, save, join: this savegame in place of the base save")
    p.add_argument("--content", type=pathlib.Path, help="directory that holds newgrf, ai, game or content_download for --save")
    p.add_argument("--format", default="lzma:2", help="join: savegame format of the server")
    p.add_argument("--rate-mbit", type=float, default=0, help="join: limit the proxy to this rate")
    p.add_argument("--rtt-ms", type=float, default=0, help="join: delay the proxy's two directions by this round trip")
    p.add_argument("--direct", action="store_true", help="join: no proxy, so no silence figures")
    p.add_argument("--unpaced", action="store_true", help="join: let the client poll the network without the 27 ms pace")
    p.add_argument("--pause-on-join", default="true", choices=["true", "false"])
    p.add_argument("--save-first", action="store_true", help="join: the server starts a savegame just before the client joins")
    p.add_argument("--set", action="append", default=[], metavar="GROUP.NAME=VALUE", help="join: a setting of the server")
    p.add_argument("--hold", type=float, default=15, help="join: seconds to stay after the client is active")
    a = p.parse_args()
    a.bin = a.bin.resolve()
    global CONTENT, BASESET, PORT
    BASESET, PORT = a.baseset or BASESET, a.port or PORT
    SETTINGS["network"]["server_port"] = PORT
    CONTENT, a.x, a.y = a.content, a.size, a.size
    if a.save:
        if a.command not in ("sim", "prof", "save", "join"):
            sys.exit(f"{a.command} does not take --save")
        a.save = a.save.resolve(strict=True)
        probe_save(a)
    globals()[a.command](a)


if __name__ == "__main__":
    main()
