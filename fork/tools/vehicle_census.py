#!/usr/bin/env python3
"""Which code reads a member of Vehicle, as the compiler sees it.

A scratch copy of src/ gets the member renamed (or marked deprecated) in vehicle_base.h and every
translation unit of a finished build is run with -fsyntax-only against it, so build/ must exist and
have been configured with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON.

Usage:
  vehicle_census.py hits <workdir> rename|deprecate <member[,member]> [jobs]
      writes <workdir>/hits.tsv: file, line, column of every read
  vehicle_census.py rows <hits.tsv>...
      the reads by function: file, function, number of lines, lines
  vehicle_census.py check <table.md> <hits.tsv>...
      functions with a read and no row "| file | function |" in the table; exit status 1 if any

It does not see: a template never instantiated, code the platform compiles out, and a tile that
reaches the reader as a copy of the member (Vehicle::GetCargoTile, a local variable, a structure).
"""
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

TREE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(TREE, 'src')


def find_hits(work, mode, members, jobs):
    scratch = os.path.join(work, 'src')
    shutil.rmtree(scratch, ignore_errors=True)
    shutil.copytree(SRC, scratch)

    header = os.path.join(scratch, 'vehicle_base.h')
    with open(header) as f:
        text = f.read()
    for member in members:
        # The declaration in struct Vehicle: one tab, a type, the name.
        pattern = re.compile(r'^(\t)((?:TileIndex|int32_t|MapLevel|int) )(%s)\b([^;(]*;)' % member, re.M)
        replacement = r'\1\2\3__census\4' if mode == 'rename' else r'\1[[deprecated("census")]] \2\3\4'
        text, count = pattern.subn(replacement, text)
        if count != 1:
            sys.exit('member %s: %d declarations matched' % (member, count))
    with open(header, 'w') as f:
        f.write(text)

    names = '|'.join(members)
    if mode == 'rename':
        wanted = re.compile(r"error: .*(has no member named [‘'](%s)[’']|[‘'](%s)[’'] was not declared"
                            r"|does not have any field named [‘'](%s)[’']|[‘'](%s)[’'] is not a member of)" % ((names,) * 4))
    else:
        wanted = re.compile(r"warning: [‘'](?:\w+::)*(%s)[’'] is deprecated" % names)

    with open(os.path.join(TREE, 'build', 'compile_commands.json')) as f:
        commands = [c for c in json.load(f) if c['file'].endswith('.cpp')]

    def compile_one(command):
        args = shlex.split(command['command'])
        out = []
        i = 0
        while i < len(args):
            if args[i] == '-o':
                i += 2
                continue
            if args[i] != '-c':
                # Sources and source include paths come from the scratch copy; generated headers stay.
                out.append(scratch if args[i] == SRC else args[i].replace(SRC + '/', scratch + '/'))
            i += 1
        out += ['-fsyntax-only', '-fno-diagnostics-show-caret', '-fdiagnostics-color=never', '-fmax-errors=0']
        return subprocess.run(out, cwd=command['directory'], capture_output=True, text=True,
                              env=dict(os.environ, LC_ALL='C.UTF-8')).stderr

    hits, others = set(), {}
    with ThreadPoolExecutor(jobs) as pool:
        for errors in pool.map(compile_one, commands):
            for line in errors.splitlines():
                found = re.match(r'^(.*?):(\d+):(\d+): (error|warning|fatal error): (.*)$', line)
                if not found:
                    continue
                path = os.path.normpath(found.group(1)).replace(scratch + '/', 'src/')
                key = (path, int(found.group(2)), int(found.group(3)))
                if wanted.search(line):
                    hits.add(key)
                elif found.group(4) != 'warning':
                    others[key] = found.group(5)

    with open(os.path.join(work, 'hits.tsv'), 'w') as f:
        for key in sorted(hits):
            f.write('%s\t%d\t%d\n' % key)
    # Errors that follow from a read; each needs a look, a read may hide in one.
    with open(os.path.join(work, 'other-errors.tsv'), 'w') as f:
        for key in sorted(others):
            f.write('%s\t%d\t%d\t%s\n' % (key + (others[key],)))
    print('translation units: %d; reads: %d in %d lines of %d files; other errors: %d' % (
        len(commands), len(hits), len({k[:2] for k in hits}), len({k[0] for k in hits}), len(others)))


def function_of_lines(path):
    """The name of the function around each line, by matching braces; lambdas and blocks belong to the function around them."""
    with open(os.path.join(TREE, path)) as f:
        text = f.read()
    # Blank out comments, strings and preprocessor lines, keeping the line structure.
    text = re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|^[ \t]*#[^\n]*',
                  lambda m: re.sub(r'[^\n]', ' ', m.group()), text, flags=re.S | re.M)
    names, stack, head, line, start = {}, [], '', 1, 1
    for ch in text:
        if ch == '{':
            name = None
            found = re.search(r'([~\w:]+|operator\W+?)\s*\(', re.sub(r'\[\[.*?\]\]|<[^<>]*>', '', head))
            if found and '[' not in head.split('(')[0] and found.group(1) not in ('if', 'for', 'while', 'switch', 'return', 'catch'):
                name = found.group(1)
            else:
                table = re.search(r'(\w+)\s*(?:\[\s*\])?\s*=\s*$', head)
                if table and not any(stack):
                    name = table.group(1)
            stack.append(name)
            if name is not None and next(n for n in stack if n is not None) == name:
                for before in range(start, line + 1):  # an initialiser list, or a body on one line
                    names[before] = name
            head = ''
        elif ch == '}':
            if stack:
                stack.pop()
            head = ''
        elif ch == ';':
            head = ''
        else:
            if not head.strip():
                start = line
            head += ch
        if ch == '\n':
            names.setdefault(line, next((n for n in stack if n is not None), '(file scope)'))
            line += 1
    return names


def rows(hit_files):
    lines = {}
    for hit_file in hit_files:
        with open(hit_file) as f:
            for entry in f:
                path, number = entry.rstrip('\n').split('\t')[:2]
                path = os.path.normpath(path)
                lines.setdefault(path, set()).add(int(number))
    result = {}
    for path, numbers in lines.items():
        names = function_of_lines(path)
        for number in sorted(numbers):
            result.setdefault((path, names.get(number, '(file scope)')), []).append(number)
    return result


def main(argv):
    if len(argv) >= 4 and argv[0] == 'hits':
        os.makedirs(argv[1], exist_ok=True)
        find_hits(os.path.abspath(argv[1]), argv[2], argv[3].split(','), int(argv[4]) if len(argv) > 4 else 2)
    elif len(argv) >= 2 and argv[0] == 'rows':
        for (path, name), numbers in sorted(rows(argv[1:]).items()):
            print('%s\t%s\t%d\t%s' % (path, name, len(numbers), ' '.join(map(str, numbers))))
    elif len(argv) >= 3 and argv[0] == 'check':
        with open(argv[1]) as f:
            table = {(m.group(1), m.group(2)) for m in re.finditer(r'^\| (src/\S+) \| `([^`]+)` \|', f.read(), re.M)}
        missing = sorted(set(rows(argv[2:])) - table)
        for path, name in missing:
            print('%s\t%s' % (path, name))
        print('functions without a row: %d' % len(missing))
        sys.exit(1 if missing else 0)
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main(sys.argv[1:])
