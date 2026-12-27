#!/usr/bin/env python3
"""Make the public copy of this fork: one commit on top of the original project's, tagged bigmaps-<number>.

The copy has no docs/fork and no workflow of the original project, its author is the GitHub noreply address,
and it is checked for anything personal before a branch and a tag name it. Nothing is pushed: the command to
do that is printed. The same source commit always gives the same copy.

Usage: fork/tools/publish.py NUMBER (--private WORD ... | --no-private-words) [--ref REF] [--upstream REF]
                             [--remote NAME]

What counts as personal is taken from this machine and this history, never written here: the git
configuration, the authors of the fork's commits, the account name and home directory and the host's names.
Names the machine does not know, such as those of family and friends, are given with --private (repeatable)
or in BIGMAPS_PRIVATE; each word of theirs is refused wherever the fork adds it as a word, and inside other
words too from four letters on. Without any, --no-private-words has to say that this is meant. In what the
fork adds, every e-mail address but the public ones is refused.

No binary file, savegame, add-on or archive is published but the two of RECORDED, at their recorded content.
"""
import argparse
import hashlib
import os
import pathlib
import platform
import pwd
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import unicodedata

TREE = pathlib.Path(__file__).resolve().parents[2]
PUBLIC_NAME = "bigmaps"
PUBLIC_EMAIL = "6516951+jacek-lewandowski@users.noreply.github.com"
WORKFLOWS = ".github/workflows/"
OWN_WORKFLOWS = "bigmaps-"  # prefix of the workflows that stay
LEFT_OUT = "docs/fork"
# Saves, scenarios, add-ons and archives: a game's data never belongs in the copy.
FORBIDDEN_SUFFIXES = {".sav", ".scn", ".scv", ".grf", ".tar", ".obg", ".obm", ".obs", ".zip", ".gz", ".xz", ".7z"}
# The game cannot be released without its extra graphics file and the picture that file is built from. Each is
# accepted at its recorded SHA-256 only, so nothing else gets through under these names. To renew after a meant
# change: look into the new file (the PNG's text and EXIF chunks, the grf's strings) for anything personal, then
# put here the output of  git show <commit>:<path> | sha256sum
RECORDED = {
    "media/baseset/openttd.grf": "80be2324c581b967ab48f54a85f3be9f29ecfc5f907d70cf3a1e22c97a791fd2",
    "media/baseset/openttd/underground.png": "618f2ed4d1f3beaaafefdf22922c9fd928bf665f4162eb920a47bcfa0551e92d",
}
NOT_A_PERSON = {"noreply@anthropic.com"}
ALLOWED_ADDRESSES = {a.casefold() for a in NOT_A_PERSON | {PUBLIC_EMAIL}}
ADDRESS = re.compile(r"[\w.+-]+@[\w-]+(?:\.[\w-]+)*\.[a-z]{2,}")
ORIGINAL_PROJECT = re.compile(r"[/:]openttd/openttd(\.git)?/*$", re.IGNORECASE)
MESSAGE = """Bigmaps fork, build {number}

OpenTTD changed so that joining a running game works for large maps and slow
links. This one commit holds all differences from the commit below it, which
is the original project's. It is not a contribution to the OpenTTD project.

Co-Authored-By: Claude <noreply@anthropic.com>
"""


def git(*args, env=None, check=True):
    # Decoded here, because text mode turns a lone carriage return into a line end.
    r = subprocess.run(["git", "-C", str(TREE), *args], capture_output=True,
                       env=None if env is None else os.environ | env)
    if check and r.returncode:
        sys.exit(f"publish.py: git {' '.join(args)}: {r.stderr.decode(errors='replace').strip()}")
    return r.stdout.decode(errors="replace").strip()


def make_commit(source, base, number):
    """The copy's commit: the source's tree without what stays private, on the original project's commit."""
    with tempfile.TemporaryDirectory() as tmp:
        index = {"GIT_INDEX_FILE": str(pathlib.Path(tmp) / "index")}
        git("read-tree", source, env=index)
        out = [LEFT_OUT]
        out += [name for name in git("ls-tree", "--name-only", source, WORKFLOWS).splitlines()
                if not name.removeprefix(WORKFLOWS).startswith(OWN_WORKFLOWS)]
        git("rm", "-r", "-q", "--cached", "--ignore-unmatch", "--", *out, env=index)
        tree = git("write-tree", env=index)
    when = git("log", "-1", "--format=%ct +0000", source)
    who = {f"GIT_{role}_{key}": value for role in ("AUTHOR", "COMMITTER")
           for key, value in (("NAME", PUBLIC_NAME), ("EMAIL", PUBLIC_EMAIL), ("DATE", when))}
    return git("commit-tree", "--no-gpg-sign", tree, "-p", base, "-m", MESSAGE.format(number=number), env=who)


def private_words(given):
    """The words of --private and BIGMAPS_PRIVATE, each once."""
    values = [*given, os.environ.get("BIGMAPS_PRIVATE", "")]
    return list(dict.fromkeys(w for value in values for w in re.split(r"[\s,]+", value) if w))


def personal(source, base, given):
    """
    What must not appear: (strings looked for in the whole tree; words looked for anywhere in what the fork
    adds; words looked for there as whole words).
    """
    log = git("log", "--format=%ae%n%ce%n%an%n%cn", f"{base}..{source}").splitlines()
    configured = [git("config", "user.email", check=False), os.environ.get("EMAIL", "")]
    addresses = {a for a in [*log[0::4], *log[1::4], *configured]
                 if "@" in a and not a.endswith("@users.noreply.github.com") and a not in NOT_A_PERSON}
    home = os.path.expanduser("~")
    account = pwd.getpwuid(os.getuid())
    names = [*log[2::4], *log[3::4], git("config", "user.name", check=False), account.pw_name,
             os.environ.get("USER", ""), pathlib.Path(home).name, account.pw_gecos.split(",")[0],
             *(a.split("@")[0] for a in addresses)]
    ordinary = {"root", "home", "user", "localhost"}
    words = {w for name in names for w in [name, *re.split(r"[\W_]+", name)]
             if len(w) >= 4 and w.casefold() not in ordinary}
    everywhere = {a: "an e-mail address" for a in addresses}
    if len(home) > 1:
        everywhere[home] = "the home directory"
    anywhere = {w: "a personal name" for w in words}
    # Put together so that this file does not find itself.
    anywhere |= {"/ho" + "me/": "a home path", "/Use" + "rs/": "a home path", "\\Use" + "rs\\": "a home path",
                 "/tmp/" + "claude": "a scratch path", "claude" + ".ai/": "a session link"}

    # A short word is part of too many others, so it is looked for as a whole word.
    whole = {name: "a personal name" for name in names if 1 < len(name) < 4 and name.casefold() not in ordinary}
    for word in given:
        parts = [p for p in re.split(r"[\W_]+", word) if len(p) > 1]
        for w in [word, *parts]:
            whole[w] = "a personal name"
            if len(w) >= 4:
                anywhere[w] = "a personal name"
    for host in (os.environ.get("AI_SANDBOX_HOST_NAME", ""), socket.gethostname(), platform.node()):
        if host and host.casefold() not in ordinary:
            whole[host] = "a host name"
    return everywhere, anywhere, whole


def folded(text):
    """Without the differences of case and of how an accented letter is composed."""
    return unicodedata.normalize("NFC", unicodedata.normalize("NFC", text).casefold())


def found(text, anywhere, whole):
    """The kinds of personal data in a line, a path or a message of what the fork adds."""
    text = folded(text)
    for address in ALLOWED_ADDRESSES:  # the public address holds the account's name and is meant to be published
        text = text.replace(address, "")
    kinds = {what for word, what in anywhere.items() if folded(word) in text}
    kinds |= {what for word, what in whole.items()
              if re.search(rf"(?<![^\W_]){re.escape(folded(word))}(?![^\W_])", text)}
    if ADDRESS.search(text):
        kinds.add("an e-mail address")
    return kinds


def check(commit, base, everywhere, anywhere, whole):
    """The problems that keep the copy from being published."""
    problems = []
    if git("ls-tree", "-r", "--name-only", commit, "--", LEFT_OUT):
        problems.append(f"{LEFT_OUT} is in the tree")
    if not git("ls-tree", "--name-only", commit, WORKFLOWS):
        problems.append(f"the workflow that builds the copy is missing from {WORKFLOWS}")

    who = git("log", "-1", "--format=%an <%ae>|%cn <%ce>", commit).split("|")
    if who != [f"{PUBLIC_NAME} <{PUBLIC_EMAIL}>"] * 2:
        problems.append("the commit is not by the public address")
    message = git("log", "-1", "--format=%B", commit)
    problems += [f"the commit message holds {what}" for what in found(message, everywhere | anywhere, whole)]

    for text, what in everywhere.items():
        hits = git("grep", "-a", "-i", "-F", "-l", "-e", text, commit, check=False)
        problems += [f"{what} ({what_file(hit)})" for hit in hits.splitlines()]

    name = None
    in_hunk = False  # an added line may itself start with "++ ", like a header
    diff = git("diff", "--no-ext-diff", "--no-textconv", "--no-renames", "--text", "--unified=0", base, commit)
    for line in diff.split("\n"):
        if line.startswith(("diff --git ", "@@ ")):
            in_hunk = line.startswith("@@ ")
        elif not in_hunk and line.startswith("+++ "):
            name = line[6:]
        elif in_hunk and line.startswith("+"):
            problems += [f"{what} ({name})" for what in found(line[1:], anywhere, whole)]  # without the diff's "+"

    # With -z a name outside ASCII comes as it is, not quoted.
    for row in filter(None, git("diff", "--no-renames", "--numstat", "-z", "--diff-filter=AMT", base, commit).split("\0")):
        adds, _, path = row.split("\t", 2)
        if path in RECORDED:
            if sha256(commit, path) != RECORDED[path]:
                problems.append(f"not the recorded content ({path})")
        else:
            if adds == "-":
                problems.append(f"a binary file ({path})")
            if pathlib.Path(path).suffix.lower() in FORBIDDEN_SUFFIXES:
                problems.append(f"a savegame, add-on or archive ({path})")
        problems += [f"{what} in a file name ({path})" for what in found(path, anywhere, whole)]

    problems += gitleaks(commit)
    return sorted(set(problems))


def sha256(commit, path):
    """Of the file's bytes as the commit holds them."""
    r = subprocess.run(["git", "-C", str(TREE), "cat-file", "blob", f"{commit}:{path}"], capture_output=True, check=True)
    return hashlib.sha256(r.stdout).hexdigest()


def what_file(hit):
    """The path of a "commit:path" line of git grep."""
    return hit.split(":", 1)[-1]


def gitleaks(commit):
    if not shutil.which("gitleaks"):
        return ["gitleaks is not installed, so secrets were not looked for"]
    with tempfile.TemporaryDirectory() as tmp:
        archive = subprocess.Popen(["git", "-C", str(TREE), "archive", commit], stdout=subprocess.PIPE)
        subprocess.run(["tar", "-x", "-C", tmp], stdin=archive.stdout, check=True)
        if archive.wait():
            return ["the tree could not be unpacked for gitleaks"]
        r = subprocess.run(["gitleaks", "dir", "--no-banner", "--redact", "--verbose", "."], cwd=tmp,
                           capture_output=True, text=True, errors="replace")
    if not r.returncode:
        return []
    files = sorted(set(re.findall(r"^File:\s+(.*)$", r.stdout, re.M)))
    return [f"gitleaks found a secret ({f})" for f in files] or [f"gitleaks failed: {r.stderr.strip()[-200:]}"]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("number", type=int, help="of the build: the tag is bigmaps-<number>")
    p.add_argument("--ref", default="HEAD", help="what to publish")
    p.add_argument("--upstream", default="origin/master", help="the original project's branch")
    p.add_argument("--remote", default="github", help="the remote the printed command pushes to")
    p.add_argument("--private", action="append", default=[], metavar="WORD", help="a word that must not be published")
    p.add_argument("--no-private-words", action="store_true", help="go on without looking for any such word")
    a = p.parse_args()
    if a.number < 0:
        p.error("NUMBER must not be negative")  # release.sh and the workflow refuse such a tag

    given = private_words(a.private)
    if given and a.no_private_words:
        p.error("--no-private-words contradicts --private or BIGMAPS_PRIVATE")
    if not given and not a.no_private_words:
        sys.exit("publish.py: refused: no private words were given, so names of other people, such as family and\n"
                 "friends, would not be looked for. Publishing cannot be undone. Give them with --private WORD\n"
                 "(repeatable) or in BIGMAPS_PRIVATE, or pass --no-private-words to go on without.")
    urls = git("remote", "get-url", "--push", "--all", a.remote, check=False).splitlines()
    if any(ORIGINAL_PROJECT.search(url) for url in [a.remote, *urls]):
        sys.exit(f"publish.py: refused: {a.remote} pushes to the original project, which must never get this copy")

    tag, branch = f"bigmaps-{a.number}", f"public/bigmaps-{a.number}"
    source = git("rev-parse", "--verify", f"{a.ref}^{{commit}}")
    base = git("merge-base", source, a.upstream)
    commit = make_commit(source, base, a.number)

    problems = check(commit, base, *personal(source, base, given))
    existing = {ref: git("rev-parse", "--verify", "-q", ref, check=False)
                for ref in (f"refs/tags/{tag}", f"refs/heads/{branch}")}
    problems += [f"{ref} exists and is something else: take another number" for ref, at in existing.items()
                 if at and at != commit]
    if problems:
        sys.exit("publish.py: refused, no tag or branch was made:\n  " + "\n  ".join(problems))

    for ref, at in existing.items():
        if not at:
            git("update-ref", ref, commit, "")
    print(f"publish.py: {tag} and {branch} are {commit}, one commit on {base[:10]} of the original project.")
    print(f"Checked: no {LEFT_OUT}, gitleaks clean, and no savegame, add-on or binary file but the game's recorded")
    print("graphics. Not found: the authors' addresses and the home directory anywhere in the tree; in what the fork")
    print("adds, a home or scratch path, a session link, the account's, git and host names, and any e-mail address")
    print("but the public ones.")
    if given:
        print(f"Looked for the given words: {', '.join(given)}.")
    else:
        print("Not looked for: names of other people (family, friends), since no words were given.")
    url = urls[0] if urls else "no such remote yet"
    print(f"\nTo publish it, and so start the build, run ({a.remote}: {url}):\n")
    print(f"  git -C {TREE} push --no-follow-tags {a.remote} refs/tags/{tag} refs/heads/{branch}:refs/heads/bigmaps-{a.number}")


if __name__ == "__main__":
    main()
