#!/usr/bin/env python3
"""Check what a joining client does when the server side ends while the tail of the map is still on its way.

A proxy holds back the tail of the map, the server is killed or kicks the client, and the client is
frozen for a moment, so that it has a progress report waiting when it gets the tail. It must then stop:
load nothing and send no ClientMapOk (loading would clear the error it shows), and after a kick still
read the reason that follows the map. The control run, with the server left alone, must join.

Usage: fork/tools/tailcheck.py [--bin BIN] [--baseset DIR] [--port N] [kill kick none]
Needs base-1024.sav of "bench.py gen --size 1024". Exit status 1 if a scenario fails.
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

FULL_PACKETS_PASSED = 10  # of about 40 in a 1024 map
MAP_DONE_SIZE = 19  # length, message authentication code and type: ServerMapDone on an encrypted connection


class TailProxy:
    """Passes the start of the map on and holds the rest until "go" is set. It then ends the connection
    if the server's side has ended, and otherwise goes on passing the server's data on."""

    def __init__(self, listen, target):
        self.target, self.held, self.complete, self.server_closed = target, b"", False, False
        self.go, self.server_ends = threading.Event(), True
        self.sock = socket.create_server(("127.0.0.1", listen))
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        with contextlib.suppress(OSError):
            client, _ = self.sock.accept()
            server = socket.create_connection(("127.0.0.1", self.target))
            threading.Thread(target=self._upstream, args=(client, server), daemon=True).start()
            buf, full = b"", 0
            server.settimeout(0.2)
            while not self.go.is_set():
                try:
                    data = server.recv(262144)
                except socket.timeout:
                    continue
                except OSError:
                    data = b""
                if not data:
                    self.server_closed = True
                    self.go.wait()
                    break
                buf += data
                while len(buf) >= 2 and len(buf) >= (size := int.from_bytes(buf[:2], "little")):
                    packet, buf = buf[:size], buf[size:]
                    full += size > 1500
                    if full > FULL_PACKETS_PASSED:
                        self.held += packet
                        self.complete |= size == MAP_DONE_SIZE
                    else:
                        client.sendall(packet)
            client.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 8 << 20)
            client.sendall(self.held)
            if not self.server_ends:
                client.sendall(buf)
                server.settimeout(None)
                while data := server.recv(262144):
                    client.sendall(data)
            client.shutdown(socket.SHUT_RDWR)
            server.close()
            client.close()

    def _upstream(self, client, server):
        with contextlib.suppress(OSError):
            while data := client.recv(65536):
                server.sendall(data)

    def close(self):
        self.go.set()
        self.sock.close()


def wait_for(condition, what, timeout=60):
    end = time.time() + timeout
    while not (value := condition()):
        if time.time() > end:
            raise TimeoutError(f"{what} not seen")
        time.sleep(0.05)
    return value


def run(a, how):
    """Return the list of failed expectations of one scenario."""
    over = {"gui.threaded_saves": "true"}
    srun, crun = bench.make_dir(f"tail-{how}-server", 1024, over), bench.make_dir(f"tail-{how}-client", 1024)
    env = {"LD_PRELOAD": str(bench.preload_lib()), "OTTD_BENCH_PACE_MS": "27"}
    proxy = TailProxy(a.port + 1, a.port)
    proxy.server_ends = how != "none"
    try:
        with bench.game(a.bin, srun, ["-D", f"127.0.0.1:{a.port}", "-g", str(bench.WORK / "base-1024.sav"), "-d", "net=9"]) as server:
            wait_for(server.mark, "start of the server")
            time.sleep(2)
            with bench.game(a.bin, crun, ["-n", f"127.0.0.1:{a.port + 1}#255", "-v", "null:ticks=2000000000", "-d", "net=9,map=1"], env=env) as client:
                wait_for(lambda: proxy.complete, "the end of the map in the proxy")
                time.sleep(0.3)
                if how != "none":
                    os.kill(client.proc.pid, signal.SIGSTOP)
                    time.sleep(0.7)
                if how == "kick":
                    hit = wait_for(lambda: server.find(r"client\[(\d+)\] status = DONE_MAP"), "DONE_MAP")
                    server.proc.stdin.write(f"kick {hit[1].group(1)} tailcheck\n".encode())
                    server.proc.stdin.flush()
                if how == "kill":
                    os.kill(server.proc.pid, signal.SIGKILL)
                if how != "none":
                    # After a kick the server keeps the connection for up to 10 s, as the frozen client does not close.
                    wait_for(lambda: proxy.server_closed, "the server closing the connection", 20)
                proxy.go.set()
                time.sleep(0.5)
                if how != "none":
                    os.kill(client.proc.pid, signal.SIGCONT)
                time.sleep(4)
                seen = {name: client.find(pattern) is not None for name, pattern in (
                    ("loaded", r"Allocating map of size 1024x1024"), ("MapOk", r"Client::SendMapOk\(\)"),
                    ("MapDone", r"Client::ReceiveServerMapDone"), ("reason", r"Client::ReceiveServerError\(\)"))}
    finally:
        proxy.close()
    wanted = {"MapDone": True, "loaded": how == "none", "MapOk": how == "none", "reason": how == "kick"}
    return [f"{name}: {seen[name]}, wanted {want}" for name, want in wanted.items() if seen[name] != want]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("scenarios", nargs="*", help="kill, kick, none; all without any")
    p.add_argument("--bin", type=pathlib.Path, default=bench.BUILD / "openttd")
    p.add_argument("--baseset", type=pathlib.Path, help="directory with OpenGFX")
    p.add_argument("--port", type=int, default=bench.PORT, help="the server's port; the proxy takes the next one")
    a = p.parse_args()
    a.bin = a.bin.resolve()
    bench.BASESET = a.baseset or bench.BASESET
    bench.SETTINGS["network"]["server_port"] = a.port
    if not (bench.WORK / "base-1024.sav").exists():
        sys.exit("run bench.py gen --size 1024 first")
    for port in (a.port, a.port + 1):
        if not bench.free_port(port):
            sys.exit(f"port {port} is in use")
    failed = False
    for how in a.scenarios or ["kill", "kick", "none"]:
        problems = run(a, how)
        failed |= bool(problems)
        print(f"tailcheck {how}: {'FAILED ' + '; '.join(problems) if problems else 'OK'}", flush=True)
    sys.exit(failed)


if __name__ == "__main__":
    main()
