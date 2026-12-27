#!/usr/bin/env python3
"""Check that release.sh, publish.py and the version detection refuse what they must.

Works in a scratch clone of this tree, with its uncommitted versions of the scripts, and removes it. Nothing is
built and nothing is pushed. Exit status 1 if a case fails.

Usage: fork/tools/releasecheck.py [--upstream REF]
"""
import argparse
import os
import pathlib
import secrets
import shutil
import socket
import string
import struct
import subprocess
import sys
import tempfile
import zlib

TREE = pathlib.Path(__file__).resolve().parents[2]
UNDER_TEST = ["fork/tools/release.sh", "fork/tools/publish.py", "cmake/scripts/FindVersion.cmake",
              ".github/workflows/bigmaps-build.yml"]
NUMBER = 9999  # a throw-away build number; the tag exists only in the scratch clone
TAG = f"bigmaps-{NUMBER}"
NOREPLY = "@users.noreply.github.com"
# Made-up words, put together so that the published copy of this file does not hold them.
SHORT, SECOND = "Q" + "zx", "J" + "yx"
FIRST = "V" + "ok"
HOST = "zz-host-" + "planted"
# The two binary files that publish.py accepts, each at its recorded content only.
GRF, PNG = "media/baseset/openttd.grf", "media/baseset/openttd/underground.png"
failed = []


def run(cwd, *cmd, env=None):
    return subprocess.run([str(c) for c in cmd], cwd=cwd, capture_output=True, text=True, errors="replace",
                          env=None if env is None else os.environ | env)


def git(cwd, *args):
    r = run(cwd, "git", *args)
    if r.returncode:
        sys.exit(f"git {' '.join(map(str, args))}: {r.stderr}")
    return r.stdout.strip()


def check(name, ok, detail=""):
    print(f"releasecheck {name}: {'OK' if ok else 'FAILED'}", flush=True)
    if not ok:
        failed.append(name)
        print("  " + "\n  ".join(detail.strip().splitlines()[-8:]))


def case(name, result, accepted, expect):
    """A case passes if the command was accepted or refused as said, and said why."""
    out = result.stdout + result.stderr
    check(name, (result.returncode == 0) == accepted and expect in out, f"exit {result.returncode}\n{out}")


def one_byte_changed(data):
    middle = len(data) // 2
    return data[:middle] + bytes([data[middle] ^ 1]) + data[middle + 1:]


def with_comment(png, text):
    """The PNG with a text chunk in front of its end chunk."""
    body = b"tEXtComment\0" + text.encode()
    end = png.rindex(b"IEND") - 4
    return png[:end] + struct.pack(">I", len(body) - 4) + body + struct.pack(">I", zlib.crc32(body)) + png[end:]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--upstream", default="origin/master", help="the original project's branch in this tree")
    a = p.parse_args()
    os.environ.pop("BIGMAPS_PRIVATE", None)  # the cases give their own words

    with tempfile.TemporaryDirectory(prefix="releasecheck-") as tmp:
        clone = pathlib.Path(tmp) / "clone"
        git(TREE, "clone", "-q", "--no-checkout", "--no-tags", TREE, clone)  # a released tag would count as a leftover
        git(clone, "checkout", "-q", "--detach", git(TREE, "rev-parse", "HEAD"))
        git(clone, "fetch", "-q", "--no-tags", "origin", f"+{git(TREE, 'rev-parse', a.upstream)}:refs/heads/upstream")
        for key in ("user.name", "user.email"):
            git(clone, "config", key, git(TREE, "config", key))
        for name in UNDER_TEST:
            if (TREE / name).exists():
                (clone / name).parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(TREE / name, clone / name)
        git(clone, "add", "-A")
        git(clone, "commit", "-q", "--allow-empty", "-m", "the scripts under test")
        source = git(clone, "rev-parse", "HEAD")
        release = [clone / "fork/tools/release.sh", "--check"]
        bare_publish = ["python3", clone / "fork/tools/publish.py", NUMBER, "--upstream", "upstream"]
        publish = [*bare_publish, "--no-private-words"]

        def script(cwd, cmd, env=None):
            if not pathlib.Path(cmd[0]).exists() and cmd[0] != "python3":
                return subprocess.CompletedProcess(cmd, 127, "", f"missing: {cmd[0]}")
            return run(cwd, *cmd, env=env)

        def refs():
            return git(clone, "for-each-ref", "--format=%(refname)", "refs/tags/bigmaps-*", "refs/heads/public")

        # release.sh
        case("release: commit without the tag", script(clone, release), False, "tag")
        git(clone, "tag", "other-1")
        case("release: another tag", script(clone, release), False, "tag")
        git(clone, "tag", TAG)
        case("release: a second tag on the commit", script(clone, release), False, "tag")
        git(clone, "tag", "-d", "other-1")
        case("release: tagged clean tree", script(clone, release), True, TAG)
        (clone / "README.md").write_text("changed\n")
        case("release: changed file", script(clone, release), False, "not clean")
        git(clone, "checkout", "-q", "README.md")
        (clone / "stray.cpp").write_text("\n")
        case("release: untracked file", script(clone, release), False, "not clean")
        (clone / "stray.cpp").unlink()
        git(clone, "tag", "-d", TAG)

        # a tree without version data
        bare = pathlib.Path(tmp) / "bare"
        bare.mkdir()
        subprocess.run(f"git -C '{clone}' archive HEAD | tar -x -C '{bare}'", shell=True, check=True)
        case("release: tree without git data", script(bare, [bare / "fork/tools/release.sh", "--check"]), False, "norev0000")
        case("version detection: tree without version data",
             run(bare, "cmake", f"-DFIND_VERSION_BINARY_DIR={tmp}/gen", f"-DCPACK_BINARY_DIR={tmp}/cpack",
                 "-DREV_MAJOR=17", "-DREV_MINOR=0", "-P", "cmake/scripts/FindVersion.cmake"),
             False, "No version detected")

        # publish.py: what must never reach the public copy
        token = "".join(secrets.choice(string.ascii_letters + string.digits) for _ in range(36))
        planted = {
            "the user's address": ("fork/tools/note.txt", f"mail {git(TREE, 'config', 'user.email')}\n", "address"),
            "the user's name": ("fork/tools/note.txt", f"by {git(TREE, 'config', 'user.name')}\n", "personal"),
            "a home path": ("PROJECT_MAP.md", f"see {os.environ['HOME']}/save\n", "home"),
            "a savegame": ("fork/tools/game.sav", "not really\n", "savegame"),
            "a secret": ("fork/tools/note.txt", f"token = ghp_{token}\n", "gitleaks"),
            "a binary file": ("fork/tools/blob.dat", "\0\1\2\n", "binary"),
            "a name in a line that looks like a diff header": ("fork/tools/note.txt", f"++ {git(TREE, 'config', 'user.name')}\n", "personal"),
            "a name after a form feed": ("fork/tools/note.txt", f"a\f{git(TREE, 'config', 'user.name')}\n", "personal"),
            "a savegame with a Polish name": ("fork/tools/za\u017c\u00f3\u0142\u0107.sav", "not really\n", "savegame"),
        }
        address = "someone" + "@" + "example.org"
        planted |= {
            "a given word of three letters": ("fork/tools/note.txt", f"by {SHORT}.\n", "personal",
                                              [*bare_publish, "--private", SHORT]),
            "one of two given words": ("fork/tools/note.txt", f"by {SECOND}_\n", "personal",
                                       [*bare_publish, "--private", f"{FIRST} {SECOND}"]),
            "a word from BIGMAPS_PRIVATE": ("fork/tools/note.txt", f"{SHORT}\n", "personal", bare_publish,
                                            {"BIGMAPS_PRIVATE": SHORT}),
            "the sandbox host's name": ("fork/tools/note.txt", f"on {HOST}\n", "host", publish,
                                        {"AI_SANDBOX_HOST_NAME": HOST}),
            "this machine's name": ("fork/tools/note.txt", f"on {socket.gethostname()}\n", "host"),
            "someone else's address": ("fork/tools/note.txt", f"mail {address}\n", "address"),
            "an address in a file name": (f"fork/tools/{address}", "x\n", "address"),
            "a Windows home path": ("fork/tools/note.txt", "C:\\Use" + "rs\\someone\\save\n", "home path"),
            "a link to another kind of session": ("fork/tools/note.txt", "https://claude" + ".ai/chat/0\n", "session link"),
            "a given word in decomposed letters": ("fork/tools/note.txt", "Zo\u0301q\n", "personal",
                                                   [*bare_publish, "--private", "Z\u00f3q"]),
        }
        grf, png = (clone / GRF).read_bytes(), (clone / PNG).read_bytes()
        planted |= {
            "one byte of the graphics file changed": (GRF, one_byte_changed(grf), f"not the recorded content ({GRF})"),
            "one byte of the picture changed": (PNG, one_byte_changed(png), f"not the recorded content ({PNG})"),
            "text in place of the picture": (PNG, b"not a picture\n", f"not the recorded content ({PNG})"),
            "a link in place of the graphics file": (GRF, pathlib.Path("opntitle.dat"), f"not the recorded content ({GRF})"),
            "a second graphics file": ("media/baseset/second.grf", grf, "add-on or archive (media/baseset/second.grf)"),
            "another picture": ("media/baseset/openttd/other.png", png, "a binary file (media/baseset/openttd/other.png)"),
            "a given word inside the picture": (PNG, with_comment(png, f"by {SHORT} ."), f"a personal name ({PNG})",
                                                [*bare_publish, "--private", SHORT]),
            "a home path inside the picture": (PNG, with_comment(png, "/ho" + "me/someone "), f"a home path ({PNG})"),
            "an address inside the graphics file": (GRF, grf + f"\n {address} \n".encode(), f"an e-mail address ({GRF})"),
        }
        for name, (path, content, why, *how) in planted.items():
            command, env = (how + [publish, None][len(how):])
            if isinstance(content, bytes):  # the whole file; a text is appended
                (clone / path).write_bytes(content)
            elif isinstance(content, pathlib.Path):  # what a link points to, which takes the file's place
                (clone / path).unlink()
                (clone / path).symlink_to(content)
            else:
                with open(clone / path, "a", encoding="utf-8") as f:
                    f.write(content)
            git(clone, "add", "-f", path)
            git(clone, "commit", "-q", "-m", f"plant {name}")
            result = script(clone, command, env)
            case(f"publish: {name}", result, False, why)
            check(f"publish: {name}, no tag or branch left", not refs(), refs())
            for ref in refs().split():  # so that one leak does not fail the next case
                git(clone, "update-ref", "-d", ref)
            git(clone, "reset", "-q", "--hard", source)  # the scratch clone only

        # The words are looked for in the accepted files too: every PNG holds this one.
        case("publish: a given word in the picture as it is", script(clone, [*bare_publish, "--private", "IHDR"]),
             False, f"a personal name ({PNG})")
        case("publish: no private words and no option", script(clone, bare_publish), False, "--no-private-words")
        check("publish: no private words, no tag or branch left", not refs(), refs())
        git(clone, "remote", "add", "theirs", "git" + "@" + "github.com:OpenTTD/OpenTTD.git")  # never contacted
        for where in ("theirs", "https://github.com/OpenTTD/OpenTTD"):
            case(f"publish: push to the original project ({where.split(':')[0]})",
                 script(clone, [*publish, "--remote", where]), False, "original project")
        check("publish: the original project, no tag or branch left", not refs(), refs())

        result = script(clone, publish)
        case("publish: the clean tree", result, True, " push --no-follow-tags github refs/tags/")
        check("publish: says what it did not look for",
              "Not looked for: names of other people" in result.stdout and "nothing personal" not in result.stdout,
              result.stdout)
        result = script(clone, [*bare_publish, "--private", f"{SHORT} {FIRST}"])
        case("publish: the clean tree with given words", result, True, f"Looked for the given words: {SHORT}, {FIRST}")
        if refs():
            commit = git(clone, "rev-parse", TAG)
            check("publish: the branch is at the tag", git(clone, "rev-parse", f"public/{TAG}") == commit)
            check("publish: one commit on the original project's",
                  git(clone, "rev-parse", f"{TAG}^@") == git(clone, "merge-base", source, "upstream"))
            check("publish: holds the graphics file and its picture",
                  git(clone, "ls-tree", "-r", "--name-only", commit, GRF, PNG).splitlines() == [GRF, PNG])
            check("publish: no docs/fork", not git(clone, "ls-tree", "-r", "--name-only", commit, "docs/fork"))
            check("publish: only the fork's workflow",
                  git(clone, "ls-tree", "--name-only", commit, ".github/workflows/") == ".github/workflows/bigmaps-build.yml")
            emails = git(clone, "log", "-1", "--format=%ae %ce", commit).split()
            check("publish: noreply addresses", len(emails) == 2 and all(e.endswith(NOREPLY) for e in emails), str(emails))
            case("publish: again gives the same commit", script(clone, publish), True, "git -C")
            git(clone, "checkout", "-q", TAG)
            case("release: the published tag", script(clone, release), True, TAG)
        else:
            check("publish: made a tag and a branch", False)

    print(f"releasecheck: {'FAILED ' + str(len(failed)) + ' cases' if failed else 'OK'}")
    sys.exit(bool(failed))


if __name__ == "__main__":
    main()
