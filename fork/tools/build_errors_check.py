#!/usr/bin/env python3
"""Check build_errors.sh, which the release workflow runs its build commands through, on made-up build logs."""

import os
import pathlib
import subprocess
import sys
import tempfile

SCRIPT = pathlib.Path(__file__).resolve().parent / "build_errors.sh"
ROOT = r"D:\a\openttd\openttd"
PREFIX = "::error title="

failures = []


def check(name, good):
    print(("ok   " if good else "FAIL ") + name)
    if not good:
        failures.append(name)


def run(text, status):
    """Run a command that prints text and exits with status; give the status, the output and the annotations."""
    with tempfile.TemporaryDirectory() as d:
        source = pathlib.Path(d, "output")
        source.write_bytes(text.encode())
        r = subprocess.run(["bash", str(SCRIPT), str(pathlib.Path(d, "log")), "sh", "-c", 'cat "$0"; exit "$1"',
                            str(source), str(status)], capture_output=True, text=True,
                           env=dict(os.environ, GITHUB_WORKSPACE=ROOT))
    lines = r.stdout.split("\n")
    notes = [line.split("::", 2)[2] for line in lines if line.startswith(PREFIX)]
    return r.returncode, r.stdout, [n.replace("%0A", "\n").replace("%25", "%") for n in notes]


status, out, notes = run("[1/2] Building\nx.cpp(1): warning C4100: unused\n[2/2] Linking\n", 0)
check("a passing build: status 0, no annotation", status == 0 and not notes)
check("a passing build: its output is shown", "[2/2] Linking" in out)

same = "".join(f"{ROOT}\\src\\a{i}.cpp(7): error C2065: 'chrono': undeclared identifier\r\n" for i in range(30))
other = [f"{ROOT}\\src\\b.cpp({i}): error C{3000 + i}: message {i} at 100%\r\n" for i in range(20)]
status, out, notes = run(same + "".join(other) + "LINK : fatal error LNK1120: 1 unresolved externals\r\n"
                         "c.cpp:3:4: error: no such thing\nd.o: undefined reference to `f'\n", 2)
check("a failing build: the status is the command's", status == 2)
check("a failing build: at most nine annotations", 0 < len(notes) <= 9)
text = "\n".join(notes)
first = text.split("\n")[:24]
check("the distinct messages come first",
      sum("C2065" in line for line in first) == 1 and sum("message " in line for line in first) == 20)
check("every kind of error line is there",
      all(s in text for s in ("LNK1120", "no such thing", "undefined reference to `f'")))
check("the checkout's folder is left out of the paths", ROOT not in text and "src\\b.cpp(3)" in text)
check("a percent sign survives, a carriage return does not", "at 100%" in text and "\r" not in text)
check("no warning is reported", "warning" not in text)
titles = [line.removeprefix("::").split("::", 1)[0] for line in out.split("\n") if line.startswith(PREFIX)]
check("the title is one property, as the runner splits them at commas",
      titles and all("," not in title for title in titles) and "Build errors%2C 24 distinct (1)" in titles[0])

status, out, notes = run("-- Configuring\nCMake Error at CMakeLists.txt:5 (find_package):\n  Could not find ZLIB.\n\n"
                         "-- Configuring incomplete, errors occurred!\n", 1)
check("a CMake error comes with its message", status == 1 and len(notes) == 1 and "Could not find ZLIB." in notes[0])

status, out, notes = run("".join(f"line {i}\n" for i in range(100)) + "ninja: build stopped\n", 1)
text = "\n".join(notes)
check("a failure without an error line: the end of the log",
      status == 1 and "ninja: build stopped" in text and "line 99" in text and "line 10\n" not in text)

status, out, notes = run("".join(f"a.cpp:{i}:1: error: thing {i} {'x' * 1000}\n" for i in range(500)), 1)
check("a flood stays within nine annotations of bounded length",
      status == 1 and len(notes) == 9 and all(len(n) <= 4000 for n in notes))

sys.exit(f"{len(failures)} failed" if failures else None)
