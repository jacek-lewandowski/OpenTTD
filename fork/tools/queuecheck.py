#!/usr/bin/env python3
"""Check that joining clients take turns and that the server never waits for a save to join.

  save   a client asks while the server saves: it is told to wait, then joins
  connectrace  the client's address resolves before the game thread goes on: it still connects and joins
  queue  a second client asks while the first downloads at a limited rate: it starts when the
         compression for the first one ended, not when that download ends; both join
  gone   the first client dies while its map is compressed: the waiting one still joins
  drop   the server drops a client (by kicking it) while its map is compressed: the server goes on running
  kick   a client is kicked while it downloads at a limited rate: it reads the reason, and the
         server ends the connection when the client has closed it
  slowkick  like kick, on the slowest link the server is built to serve (0.1 Mbit/s)
  frozen a kicked client does not react any more: the server ends the connection after 10 s

The host ends the game while a client is behind a limited link; the client has to read why:

  newload     the host loads another game, during the download: the client reads it and joins again
  slownewload the same on a link of 0.1 Mbit/s: the client reads it and asks to join again
  loadedload  the host loads another game while the client loads the map
  behindload  the host loads another game while the client catches up
  joinload    the host loads another game as a client's transfer begins: the client gets into it
  joinload2   the same with a second client waiting for its turn: both get in
  reload      the host stops the game and starts it again: the client reads that the server closed
  quit        the host quits, on a link of 100 Mbit/s: the client reads it, the process ends at once
  slowquit    the host quits on a link of 0.1 Mbit/s: the process still ends at once
  frozenquit  the host quits while the client does not react: the process still ends at once

With the server's default settings, the rules that drop a joining client (waits are minutes):

  slow    a download under the minimum rate (0.25 Mbit/s) is dropped after 30 s and reads why
  stalled a client that freezes while downloading is dropped 30-35 s later
  loading a client that freezes while loading is dropped after the allowance for the map size
  live    a client on a 1 Mbit/s link is not dropped and joins

Catching up after the map has loaded, with a slowed client made by stopping its process most of the time:

  nopause     the game runs on: the client keeps reading the network and joins
  catchup     a slowed client that needs more than 30 s to catch up with the running game joins
  behind      a client too slow to come closer is dropped after 30 s and reads why
  paused      a client that freezes while the game waits for it is dropped after 60 s
  unjoined    a client dropped before it has joined writes no emergency save
  joined      a client dropped while in the game writes one
  lost        the server dies during the download: the client names the stage and the bytes
  lostcatchup the server dies while the client catches up: the client names the stage

Usage: fork/tools/queuecheck.py [--bin BIN] [--baseset DIR] [--port N] [--size N] [--rate-mbit R]
                                [--set GROUP.NAME=VALUE ...]
                                [save connectrace queue gone drop kick slowkick frozen slow stalled loading live
                                 nopause catchup behind paused unjoined joined lost lostcatchup
                                 newload slownewload loadedload behindload joinload joinload2 reload quit slowquit
                                 frozenquit]
Needs base-<size>.sav of "bench.py gen". Exit status 1 if a scenario fails.
"""
import argparse
import contextlib
import os
import pathlib
import signal
import socket
import sys
import threading
import time

sys.dont_write_bytecode = True  # importing bench must not leave files in fork/tools
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bench


def wait_for(condition, what, timeout=120):
    end = time.time() + timeout
    while not (value := condition()):
        if time.time() > end:
            raise TimeoutError(f"{what} not seen")
        time.sleep(0.05)
    return value


def when(game, pattern):
    return wait_for(lambda: game.find(pattern), pattern)[0]


@contextlib.contextmanager
def client(a, how, name, port, extra_env=None):
    run = bench.make_dir(f"queue-{how}-{name}", a.size)
    env = {"LD_PRELOAD": str(bench.preload_lib()), "OTTD_BENCH_PACE_MS": "27", **(extra_env or {})}
    with bench.game(a.bin, run, ["-n", f"127.0.0.1:{port}#255", "-v", "null:ticks=2000000000", "-d", "net=9"],
                    env=env) as game:
        yield game


def client_id(server, status, nth=0):
    """The number the server gave to the nth client that reached this state."""
    pattern = rf"client\[(\d+)\] status = {status}$"
    ids = lambda: list(dict.fromkeys(m.group(1) for _, t in list(server.lines) if (m := bench.re.search(pattern, t))))
    return wait_for(lambda: ids()[nth] if len(ids()) > nth else None, f"client {nth} in {status}")


def save(a, server):
    server.proc.stdin.write(b"save first\n")
    server.proc.stdin.flush()
    when(server, r"successfully saved")  # printed at the end of the dump; a thread compresses
    with client(a, "save", "client1", a.port) as first:
        cid = client_id(server, "(?:MAP|MAP_WAIT)")
        when(server, rf"client\[{cid}\] status = ACTIVE")
        waited = server.find(rf"client\[{cid}\] status = MAP_WAIT")
        told = first.find(r"Client::ReceiveServerWaitForMap\(\)")
        if waited:
            started = when(server, "client\\[" + cid + "\\] status = MAP$")
            print(f"  waited {started - waited[0]:.2f} s for the running save", flush=True)
    return [] if waited and told else ["the client was not told to wait for the running save"]


def connectrace(a, server):
    """The order of two lines in TCPConnecter::CheckActivity, forced by preload.c."""
    with client(a, "connectrace", "client1", a.port, {"OTTD_BENCH_CREATOR_SLEEP_MS": "200"}) as first:
        try:
            client_id(server, "ACTIVE")
            problems = []
        except TimeoutError:
            problems = [f"the client did not join; its last line: {first.lines[-1][1]}"]
        lines = [text for _, text in list(first.lines)]
    # Without this a preload that no longer delays the right thread would let the check pass on any order.
    resolved = next((i for i, text in enumerate(lines) if "resolved in:" in text), len(lines))
    attempt = next((i for i, text in enumerate(lines) if "Attempting to connect" in text), len(lines))
    if not any("the creator of a thread slept" in text for text in lines[resolved:attempt]):
        problems.append("the game thread did not sleep while the address resolved, so the case was not met")
    return problems


def queue(a, server):
    proxy = bench.Proxy(a.port + 1, a.port, a.rate_mbit)
    try:
        with client(a, "queue", "client1", a.port + 1) as first:
            one = client_id(server, "MAP")
            with client(a, "queue", "client2", a.port) as second:
                two = client_id(server, "MAP", 1)
                started = when(server, rf"client\[{two}\] status = MAP$")
                compressed = when(server, rf"client\[{one}\] map compressed")
                downloaded = when(first, r"Client::ReceiveServerMapDone")
                when(server, rf"client\[{one}\] status = ACTIVE")
                when(server, rf"client\[{two}\] status = ACTIVE")
                told = second.find(r"Client::ReceiveServerWaitForMap\(\)")
    finally:
        proxy.close()
    print(f"  second transfer began {started - compressed:.2f} s after the first compression ended, "
          f"{downloaded - started:.2f} s before the first download ended", flush=True)
    problems = [] if told else ["the second client was not told to wait"]
    if not compressed <= started < compressed + 1:
        problems.append("the second transfer did not begin when the first compression ended")
    if not started < downloaded:
        problems.append("the second transfer waited for the first download")
    return problems


def gone(a, server):
    with client(a, "gone", "client1", a.port) as first:
        one = client_id(server, "MAP")
        with client(a, "gone", "client2", a.port) as second:
            two = client_id(server, "MAP_WAIT")
            os.killpg(first.proc.pid, signal.SIGKILL)
            early = server.find(rf"client\[{one}\] map compressed")
            when(server, rf"client\[{two}\] status = ACTIVE")
            told = second.find(r"Client::ReceiveServerWaitForMap\(\)")
    problems = [] if told else ["the second client was not told to wait"]
    if early:
        problems.append("the first client died only after its compression ended, so nothing was cancelled")
    return problems


def drop(a, server):
    with client(a, "drop", "client1", a.port) as first:
        cid = client_id(server, "MAP")
        server.proc.stdin.write(f"kick {cid} queuecheck\n".encode())
        server.proc.stdin.flush()
        when(server, rf"client\[{cid}\] SendError\(\)")
        early = server.find(r"map compressed")
        told = when(first, r"Client::ReceiveServerError\(\)")
        time.sleep(1)  # a crash would follow the drop in the same frame
        alive = server.find(r"Crash encountered") is None
        if alive:
            server.proc.stdin.write(b"getdate\n")
            server.proc.stdin.flush()
            when(server, r"Date: ")
    problems = [] if told and alive else ["the client was not told" if alive else "the server crashed"]
    if early:
        problems.append("the client was dropped only after the compression ended")
    return problems


KICKED = 12  # NetworkErrorCode::Kicked
TIMEOUT_MAP = 18  # NetworkErrorCode::TimeoutMap
TIMEOUT_JOIN = 19  # NetworkErrorCode::TimeoutJoin
SLOW_RATE_MBIT = 0.25  # about 30 KiB/s, under the default minimum of 64
LIVE_RATE_MBIT = 1  # about 122 KiB/s
DOWNLOADED_BEFORE_KICK = 2 * bench.MIB
SLOWEST_RATE_MBIT = 0.1  # the slowest link on which the reason still arrives; far below any drop rule
DOWNLOADED_BEFORE_SLOWKICK = 256 * 1024  # 2 MiB would take three minutes there


@contextlib.contextmanager
def kicked_download(a, server, how, downloaded=DOWNLOADED_BEFORE_KICK):
    """A client behind a slow link, kicked in the middle of its map. Yields the client, its number and the time."""
    proxy = bench.Proxy(a.port + 1, a.port, a.rate_mbit)
    try:
        with client(a, how, "client1", a.port + 1) as first:
            cid = client_id(server, "MAP")
            wait_for(lambda: any(int(m.group(1)) >= downloaded for _, t in list(first.lines)
                                 if (m := bench.re.search(r"Client::SendMapProgress\(\): received=(\d+)", t))),
                     "the start of the download", 240)
            if how == "frozen":
                os.kill(first.proc.pid, signal.SIGSTOP)
            kicked = time.time()
            server.proc.stdin.write(f"kick {cid} queuecheck\n".encode())
            server.proc.stdin.flush()
            try:
                yield first, cid, kicked
            finally:
                if how == "frozen":
                    os.kill(first.proc.pid, signal.SIGCONT)
    finally:
        proxy.close()


def connection_end(server, cid):
    """When and why the server ended the connection of a client it had dropped."""
    when_ended, hit = wait_for(lambda: server.find(rf"client\[{cid}\] connection ended: (.*)"), "the end of the connection", 30)
    return when_ended, hit.group(1)


def kick(a, server, how="kick", downloaded=DOWNLOADED_BEFORE_KICK):
    with kicked_download(a, server, how, downloaded) as (first, cid, kicked):
        finished = first.find(r"Client::ReceiveServerMapDone")
        told, hit = wait_for(lambda: first.find(r"Client::ReceiveServerError\(\): error=(\d+)"), "the reason", 30)
        _, why = connection_end(server, cid)
    errors = [t for _, t in list(server.lines) if "SendError(): error=" in t]
    print(f"  the reason arrived {told - kicked:.2f} s after the kick; connection ended: {why}", flush=True)
    problems = [] if int(hit.group(1)) == KICKED else [f"the client was told error {hit.group(1)}"]
    if finished:
        problems.append("the download had ended before the kick")
    if len(errors) != 1:
        problems.append(f"the server sent {len(errors)} errors")
    if why != "closed by the client":
        problems.append("the connection was not closed by the client")
    return problems


def slowkick(a, server):
    a.rate_mbit, rate = SLOWEST_RATE_MBIT, a.rate_mbit
    try:
        return kick(a, server, "slowkick", DOWNLOADED_BEFORE_SLOWKICK)
    finally:
        a.rate_mbit = rate


def frozen(a, server):
    with kicked_download(a, server, "frozen") as (_, cid, kicked):
        ended, why = connection_end(server, cid)
        server.proc.stdin.write(b"getdate\n")
        server.proc.stdin.flush()
        when(server, r"Date: ")
    print(f"  connection ended {ended - kicked:.2f} s after the kick: {why}", flush=True)
    return [] if why == "time limit" and 9.5 < ended - kicked < 12 else ["the connection was not held for 10 s"]


def told_why(client, expected):
    """The problems with what a dropped client was told."""
    _, hit = wait_for(lambda: client.find(r"Client::ReceiveServerError\(\): error=(\d+)"), "the reason", 30)
    return [] if int(hit.group(1)) == expected else [f"the client was told error {hit.group(1)}"]


def reported(client, at_least):
    """Wait until the client has reported this many bytes of the map."""
    wait_for(lambda: any(int(m.group(1)) >= at_least for _, t in list(client.lines)
                         if (m := bench.re.search(r"Client::SendMapProgress\(\): received=(\d+)", t))),
             "the start of the download", 240)


def dropped(server):
    """When the server dropped a client, and what it wrote about it."""
    when_dropped, hit = wait_for(lambda: server.find(r"Client #\d+ .* is dropped because (.*)"), "the drop", 240)
    print(f"  server: {hit.group(0)}", flush=True)
    return when_dropped


def slow(a, server):
    proxy = bench.Proxy(a.port + 1, a.port, SLOW_RATE_MBIT)
    try:
        with client(a, "slow", "client1", a.port + 1) as first:
            cid = client_id(server, "MAP")
            began = when(first, r"Client::ReceiveServerMapBegin")
            ended = dropped(server)
            problems = told_why(first, TIMEOUT_MAP)
            _, why = connection_end(server, cid)
    finally:
        proxy.close()
    print(f"  dropped {ended - began:.2f} s after the download began at {SLOW_RATE_MBIT} Mbit/s; "
          f"connection ended: {why}", flush=True)
    if not 30 <= ended - began <= 45:
        problems.append("not dropped 30 s after data began to wait")
    return problems


def stalled(a, server):
    proxy = bench.Proxy(a.port + 1, a.port, a.rate_mbit)
    try:
        with client(a, "stalled", "client1", a.port + 1) as first:
            reported(first, DOWNLOADED_BEFORE_KICK)
            os.killpg(first.proc.pid, signal.SIGSTOP)
            frozen_at = time.time()
            try:
                ended = dropped(server)
            finally:
                os.killpg(first.proc.pid, signal.SIGCONT)
            problems = told_why(first, TIMEOUT_MAP)
    finally:
        proxy.close()
    print(f"  dropped {ended - frozen_at:.2f} s after the client froze during the download", flush=True)
    return problems + ([] if 30 <= ended - frozen_at <= 35 else ["not dropped 30-35 s after it froze"])


def loading(a, server):
    with client(a, "loading", "client1", a.port) as first:
        done = when(first, r"Client::ReceiveServerMapDone")
        time.sleep(0.5)  # the final report has left; loading takes seconds
        os.killpg(first.proc.pid, signal.SIGSTOP)
        try:
            loaded = first.find(r"Client::SendMapOk")
            ended = dropped(server)
        finally:
            os.killpg(first.proc.pid, signal.SIGCONT)
        problems = told_why(first, TIMEOUT_JOIN)
    allowance = 60 + 4 * a.size * a.size / (1024 * 1024)
    print(f"  dropped {ended - done:.2f} s after the last map packet, allowance {allowance:g} s", flush=True)
    if loaded:
        problems.append("the client had loaded before it was frozen")
    return problems + ([] if allowance - 1 <= ended - done <= allowance + 5 else ["not dropped after the allowance"])


def live(a, server):
    proxy = bench.Proxy(a.port + 1, a.port, LIVE_RATE_MBIT)
    try:
        with client(a, "live", "client1", a.port + 1) as first:
            began = when(first, r"Client::ReceiveServerMapBegin")
            end = time.time() + 900
            while not (hit := server.find(r"client\[\d+\] status = ACTIVE|is dropped because.*")):
                if time.time() > end:
                    raise TimeoutError("neither a drop nor the join seen")
                time.sleep(0.2)
            downloaded = first.find(r"Client::ReceiveServerMapDone")
    finally:
        proxy.close()
    if "dropped" in hit[1].group(0):
        return [f"the server dropped it: {hit[1].group(0)}"]
    print(f"  joined at {LIVE_RATE_MBIT} Mbit/s, download took {downloaded[0] - began:.2f} s", flush=True)
    return []


# Run and stop times of a throttled client, in seconds.
SLOWED = (0.05, 0.05)  # needs more than 30 s for what it missed during the download, but gains
TOO_SLOW = (0.02, 0.48)  # slower than the game


@contextlib.contextmanager
def throttled(game, run_s, stop_s):
    """Stop the process for most of the time, as a computer too slow for the game would."""
    done = threading.Event()

    def work():
        while not done.is_set() and game.end is None:
            with contextlib.suppress(ProcessLookupError):
                os.killpg(game.proc.pid, signal.SIGSTOP)
            done.wait(stop_s)
            with contextlib.suppress(ProcessLookupError):
                os.killpg(game.proc.pid, signal.SIGCONT)
            done.wait(run_s)

    thread = threading.Thread(target=work)
    thread.start()
    try:
        yield
    finally:
        done.set()
        thread.join()
        with contextlib.suppress(ProcessLookupError):
            os.killpg(game.proc.pid, signal.SIGCONT)


@contextlib.contextmanager
def behind_client(a, how):
    """A client whose download is slow enough to leave it far behind the running game. Yields it once loaded."""
    proxy = bench.Proxy(a.port + 1, a.port, a.rate_mbit)
    try:
        with client(a, how, "client1", a.port + 1) as first:
            client_id(server_of[how], "MAP")
            yield first, when(first, r"Client::SendMapOk")
    finally:
        proxy.close()


def longest_read_gap(client, since, until):
    """The longest time between two signs in the client's log that it read the network, while catching up."""
    times = [since] + [t for t, text in list(client.lines) if since < t < until and "Client::CatchingUp" in text] + [until]
    return max(y - x for x, y in zip(times, times[1:]))


def joins_running_game(a, server, how, pace):
    server_of[how] = server
    with behind_client(a, how) as (first, loaded):
        with throttled(first, *pace) if pace else contextlib.nullcontext():
            active, hit = wait_for(lambda: server.find(r"client\[\d+\] status = ACTIVE|is dropped because (.*)"),
                                   "neither a drop nor the join", 400)
        if "dropped" in hit.group(0):
            return None, [f"the server dropped it {active - loaded:.2f} s after it loaded: {hit.group(0)}"]
        time.sleep(1)
        checked = first.find(r"first sync check passed")
        closed = first.find(r"Closed client connection")
        told = first.find(r"Client::ReceiveServerError")
    acks = [t for t, text in list(server.lines) if "ReceiveClientAck()" in text and t < active]
    gap = longest_read_gap(first, loaded, checked[0]) if checked else None
    print(f"  joined {active - loaded:.2f} s after loading; {len(acks)} acks before; "
          f"longest time without reading {gap if gap is None else round(gap, 2)} s", flush=True)
    problems = []
    if closed or told:
        problems.append("the connection did not stay up")
    if not checked or active < checked[0]:
        problems.append("the server made it active before its first sync check")
    elif gap > 1:
        problems.append("the client did not read the network every second")
    return active - loaded, problems


def nopause(a, server):
    return joins_running_game(a, server, "nopause", None)[1]


def catchup(a, server):
    took, problems = joins_running_game(a, server, "catchup", SLOWED)
    if took is not None and took <= 30:
        problems.append("it caught up within 30 s, so the case was not met")
    return problems


def behind(a, server):
    server_of["behind"] = server
    with behind_client(a, "behind") as (first, loaded):
        with throttled(first, *TOO_SLOW):
            ended = dropped(server)
            problems = told_why(first, TIMEOUT_JOIN)
            time.sleep(3)
        saves = netsaves(first)
    print(f"  dropped {ended - loaded:.2f} s after it loaded; emergency saves: {saves}", flush=True)
    problems += ["it wrote an emergency save"] if saves else []
    return problems + ([] if 30 <= ended - loaded <= 36 else ["not dropped 30 s after it stopped gaining"])


def paused(a, server):
    # With a long round trip the server's first sync check is still on its way when the client freezes.
    proxy = bench.Proxy(a.port + 1, a.port, rtt_ms=1000)
    try:
        with client(a, "paused", "client1", a.port + 1) as first:
            loaded = when(server, r"status = PRE_ACTIVE")
            os.killpg(first.proc.pid, signal.SIGSTOP)
            try:
                ended = dropped(server)
            finally:
                os.killpg(first.proc.pid, signal.SIGCONT)
            problems = told_why(first, TIMEOUT_JOIN)
    finally:
        proxy.close()
    print(f"  dropped {ended - loaded:.2f} s after it loaded, in a paused game", flush=True)
    return problems + ([] if 59 <= ended - loaded <= 62 else ["not dropped after 60 s"])


def netsaves(client):
    return sorted(f.name for f in client.run.glob("save/autosave/netsave*"))


def kick_and_look(server, first, cid):
    server.proc.stdin.write(f"kick {cid} queuecheck\n".encode())
    server.proc.stdin.flush()
    problems = told_why(first, KICKED)
    time.sleep(5)  # time for a save that should not be made
    return problems


def unjoined(a, server):
    with client(a, "unjoined", "client1", a.port) as first:
        cid = client_id(server, "MAP")
        when(first, r"Client::ReceiveServerMapDone")
        time.sleep(0.5)  # the final report has left; loading takes seconds
        os.killpg(first.proc.pid, signal.SIGSTOP)
        try:
            server.proc.stdin.write(f"kick {cid} queuecheck\n".encode())
            server.proc.stdin.flush()
            when(server, rf"client\[{cid}\] SendError\(\)")
        finally:
            os.killpg(first.proc.pid, signal.SIGCONT)
        problems = told_why(first, KICKED)
        time.sleep(5)  # time for a save that should not be made
        saves = netsaves(first)
    print(f"  emergency saves of a client dropped after loading, before joining: {saves}", flush=True)
    return problems + (["it wrote an emergency save"] if saves else [])


def joined(a, server):
    with client(a, "joined", "client1", a.port) as first:
        cid = client_id(server, "ACTIVE")
        time.sleep(2)
        problems = kick_and_look(server, first, cid)
        saves = netsaves(first)
    print(f"  emergency saves of a client dropped in the game: {saves}", flush=True)
    return problems + ([] if saves else ["it wrote no emergency save"])


def lost_message(first, pattern):
    _, hit = wait_for(lambda: first.find(r"Connection lost: (.*)"), "the message about the lost connection", 30)
    time.sleep(3)
    saves = netsaves(first)
    print(f"  the client says: {hit.group(1)}; emergency saves: {saves}", flush=True)
    problems = [] if bench.re.search(pattern, hit.group(1)) else ["the message does not name the stage"]
    return problems + (["it wrote an emergency save"] if saves else [])


def lost(a, server):
    proxy = bench.Proxy(a.port + 1, a.port, a.rate_mbit)
    try:
        with client(a, "lost", "client1", a.port + 1) as first:
            reported(first, 8 * bench.MIB)  # by then the server has compressed the map and told its size
            os.killpg(server.proc.pid, signal.SIGKILL)
            return lost_message(first, r"downloading the map: .+ of .+ received")
    finally:
        proxy.close()


def lostcatchup(a, server):
    server_of["lostcatchup"] = server
    with behind_client(a, "lostcatchup") as (first, _):
        with throttled(first, *TOO_SLOW):
            time.sleep(3)
            os.killpg(server.proc.pid, signal.SIGKILL)
            return lost_message(first, r"catching up with the game")


class Relay(bench.Proxy):
    """A proxy that also relays the connection of a client that joins again."""

    def _serve(self):
        while self.sock.fileno() != -1:
            super()._serve()

    def close(self):
        with contextlib.suppress(OSError):
            self.sock.shutdown(socket.SHUT_RDWR)  # closing alone does not end a waiting accept
        super().close()


EXIT_WAIT = 3.5  # s from "quit" to the end of the process: the 2 s for the notice and the game's own end
FAST_RATE_MBIT = 100  # a link on which what is on its way arrives well within the 2 s of a quitting host


def command(server, text):
    server.proc.stdin.write(f"{text}\n".encode())
    server.proc.stdin.flush()
    return time.time()


def count(game, pattern):
    return sum(1 for _, text in list(game.lines) if bench.re.search(pattern, text))


def read_why(first, notice):
    """When the client read the notice, and the problems if it read something else instead."""
    at, hit = wait_for(lambda: first.find(rf"Client::Receive(Server{notice})\(\)|Connection lost: .*"),
                       "the end of the connection at the client", 60)
    return at, [] if hit.group(1) else [f"the client says: {hit.group(0)}"]


def load_other(server, size):
    """The console command with which the host loads another game."""
    (server.run / "save").mkdir(exist_ok=True)
    with contextlib.suppress(FileExistsError):
        (server.run / "save" / "other.sav").symlink_to(bench.WORK / f"base-{size}.sav")
    return "load other"


def end_game(server, first, how, since):
    """Load another game or stop and restart this one. Returns the notice's problems."""
    if how == "reload":
        text, notice = "reload", "Shutdown"
    else:
        text, notice = load_other(server, since), "NewGame"
    asked = command(server, text)
    started = wait_for(lambda: (m := server.mark()) and m > asked and m, "the next game")
    read, problems = read_why(first, notice)
    print(f"  the next game began {started - asked:.2f} s after the command; "
          f"the client read the end {read - asked:.2f} s after it", flush=True)
    return problems, started - asked


def rejoins(a, server, first, joins):
    """Wait until the client asks to join the next game; with joins, until it is in it."""
    try:
        wait_for(lambda: count(first, r"Client::SendJoin\(\)") >= 2, "the second join", 30)
        if joins:
            wait_for(lambda: count(server, r"client\[\d+\] status = ACTIVE"), "the client in the next game", 400)
    except TimeoutError as e:
        return [str(e)]
    return []


@contextlib.contextmanager
def during_download(a, server, how, rate, downloaded):
    """A client behind a limited link, in the middle of its map, when the game is ended."""
    proxy = Relay(a.port + 1, a.port, rate)
    try:
        with client(a, how, "client1", a.port + 1) as first:
            client_id(server, "MAP")
            reported(first, downloaded)
            yield first
    finally:
        proxy.close()


def newload(a, server, how="newload", rate=None, downloaded=DOWNLOADED_BEFORE_KICK, joins=True):
    with during_download(a, server, how, rate or a.rate_mbit, downloaded) as first:
        problems, took = end_game(server, first, "load", a.size)
        notice = first.find(r"Client::ReceiveServerNewGame\(\)|Connection lost: .*")
        if (done := first.find(r"Client::ReceiveServerMapDone")) and notice and done[0] < notice[0]:
            problems.append("the download had ended before the command")
        problems += rejoins(a, server, first, joins)
    return problems


def slownewload(a, server):
    return newload(a, server, "slownewload", SLOWEST_RATE_MBIT, DOWNLOADED_BEFORE_SLOWKICK, False)


def loadedload(a, server):
    proxy = Relay(a.port + 1, a.port, a.rate_mbit)
    try:
        with client(a, "loadedload", "client1", a.port + 1) as first:
            when(first, r"Client::ReceiveServerMapDone")
            problems, _ = end_game(server, first, "load", a.size)
            return problems + rejoins(a, server, first, True)
    finally:
        proxy.close()


def behindload(a, server):
    server_of["behindload"] = server
    with behind_client(a, "behindload") as (first, _):
        with throttled(first, *SLOWED):
            time.sleep(2)
            early = server.find(r"client\[\d+\] status = ACTIVE")
            problems, _ = end_game(server, first, "load", a.size)
    return problems + (["the client had caught up before the command"] if early else [])


JOINLOAD_ROUNDS = 5  # the order of the notice and the new listener is a matter of timing


def in_next_game(game):
    """"in" once a client that asked to join again has been accepted by the game, or what it says instead."""
    def seen():
        joins = 0
        for _, text in list(game.lines):
            if "Client::SendJoin()" in text:
                joins += 1
            elif joins >= 2 and "first sync check passed" in text:
                return "in"
            elif "Connection lost: " in text:
                return text[text.index("Connection lost: "):]
        return None
    try:
        return wait_for(seen, "the client in the next game", 60)
    except TimeoutError as e:
        return f"{e}; its last line: {game.lines[-1][1]}"  # the logs of a round are gone with the next run


def joinload(a, server, how="joinload", clients=1):
    problems = []
    for round_ in range(1, JOINLOAD_ROUNDS + 1):
        since = len(server.lines)
        reached = lambda status: any(bench.re.search(rf"client\[\d+\] status = {status}$", t)
                                     for _, t in list(server.lines)[since:])
        with contextlib.ExitStack() as stack:
            # Started together: a second client started later can come after the first map is compressed.
            joining = [stack.enter_context(client(a, how, f"r{round_}c{n + 1}", a.port)) for n in range(clients)]
            for status in ["MAP", "MAP_WAIT"][:clients]:
                wait_for(lambda: reached(status), f"a client in {status}")
            asked = command(server, load_other(server, a.size))
            ends = [in_next_game(game) for game in joining]
            for game in joining:
                done = game.find(r"Client::ReceiveServerMapDone")
                notice = game.find(r"Client::ReceiveServerNewGame\(\)")
                if done and notice and done[0] < notice[0]:
                    problems.append(f"round {round_}: the download had ended before the command")
            print(f"  round {round_}: {', '.join(ends)} ({time.time() - asked:.2f} s)", flush=True)
        problems += [f"round {round_}, client {n + 1}: {end}" for n, end in enumerate(ends) if end != "in"]
    return problems


def joinload2(a, server):
    return joinload(a, server, "joinload2", 2)


def reload(a, server):
    with during_download(a, server, "reload", a.rate_mbit, DOWNLOADED_BEFORE_KICK) as first:
        return end_game(server, first, "reload", a.size)[0]


def quit_game(a, server):
    """Ask the host to quit. Returns when, and the problems with how long the process took to end."""
    asked = command(server, "quit")
    wait_for(lambda: server.end, "the end of the process", 30)
    print(f"  the process ended {server.end - asked:.2f} s after the command", flush=True)
    return asked, [] if server.end - asked < EXIT_WAIT else ["the host waited when quitting"]


def quit(a, server):
    with during_download(a, server, "quit", FAST_RATE_MBIT, DOWNLOADED_BEFORE_KICK) as first:
        asked, problems = quit_game(a, server)
        finished = first.find(r"Client::ReceiveServerMapDone")
        read, told = read_why(first, "Shutdown")
    print(f"  the client read the end {read - asked:.2f} s after the command", flush=True)
    return problems + told + (["the download had ended before the command"] if finished else [])


def slowquit(a, server):
    with during_download(a, server, "slowquit", SLOWEST_RATE_MBIT,
                                                    DOWNLOADED_BEFORE_SLOWKICK) as first:
        _, problems = quit_game(a, server)
        _, hit = wait_for(lambda: first.find(r"Client::ReceiveServerShutdown\(\)|Connection lost: .*"), "the end", 60)
    print(f"  the client says: {hit.group(0)}", flush=True)
    return problems


def frozenquit(a, server):
    with during_download(a, server, "frozenquit", a.rate_mbit,
                                                    DOWNLOADED_BEFORE_KICK) as first:
        os.killpg(first.proc.pid, signal.SIGSTOP)
        try:
            return quit_game(a, server)[1]
        finally:
            os.killpg(first.proc.pid, signal.SIGCONT)


server_of = {}
RUNNING_GAME = ("nopause", "catchup", "behind", "lostcatchup", "behindload")
ENDED_GAME = ("newload", "slownewload", "loadedload", "behindload", "joinload", "joinload2", "reload", "quit", "slowquit",
              "frozenquit")


def run(a, how):
    """Return the list of failed expectations of one scenario."""
    over = {"gui.threaded_saves": "true"} | dict(item.split("=", 1) for item in a.set)
    if how in ("kick", "slowkick", "frozen", *ENDED_GAME):  # a slow download must not be dropped before the kick
        over["network.join_min_rate"] = 0
    if how in RUNNING_GAME:
        over["network.pause_on_join"] = "false"
    srun = bench.make_dir(f"queue-{how}-server", a.size, over)
    args = ["-D", f"127.0.0.1:{a.port}", "-g", str(bench.WORK / f"base-{a.size}.sav"), "-d", "net=9"]
    try:
        with bench.game(a.bin, srun, args) as server:
            wait_for(server.mark, "start of the server")
            time.sleep(2)
            problems = globals()[how](a, server)
            if server.end is not None and how not in ("lost", "lostcatchup", "quit", "slowquit", "frozenquit"):
                problems.append("the server stopped")
    except TimeoutError as e:
        problems = [str(e)]
    return problems


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("scenarios", nargs="*", help="the scenarios named above; all without any")
    p.add_argument("--bin", type=pathlib.Path, default=bench.BUILD / "openttd")
    p.add_argument("--baseset", type=pathlib.Path, help="directory with OpenGFX")
    p.add_argument("--port", type=int, default=bench.PORT, help="the server's port; the proxy takes the next one")
    p.add_argument("--size", type=int, default=4096, choices=[1024, 2048, 4096, 8192], help="of the base save")
    p.add_argument("--rate-mbit", type=float, default=10, help="queue, kick, frozen, stalled: the first client's download")
    p.add_argument("--set", action="append", default=[], metavar="GROUP.NAME=VALUE", help="a setting of the server")
    a = p.parse_args()
    a.bin = a.bin.resolve()
    bench.BASESET = a.baseset or bench.BASESET
    bench.SETTINGS["network"]["server_port"] = a.port
    if not (bench.WORK / f"base-{a.size}.sav").exists():
        sys.exit(f"run bench.py gen --size {a.size} first")
    for port in (a.port, a.port + 1):
        if not bench.free_port(port):
            sys.exit(f"port {port} is in use")
    failed = False
    for how in a.scenarios or ["save", "connectrace", "queue", "gone", "drop", "kick", "slowkick", "frozen",
                               "slow", "stalled", "loading", "live",
                               "nopause", "catchup", "behind", "paused", "unjoined", "joined", "lost", "lostcatchup",
                               *ENDED_GAME]:
        problems = run(a, how)
        failed |= bool(problems)
        print(f"queuecheck {how}: {'FAILED ' + '; '.join(problems) if problems else 'OK'}", flush=True)
    sys.exit(failed)


if __name__ == "__main__":
    main()
