#!/usr/bin/env python3
"""Read the chunks of a savegame, so that two game states can be compared part by part.

Usage: fork/tools/chunks.py A.sav B.sav    print the chunks that differ; exit status 1 if any does
"""
import lzma
import pathlib
import sys
import zlib

END = b"\0\0\0\0"
HEADER = 8  # compression tag and savegame version


def uncompressed(path):
    data = pathlib.Path(path).read_bytes()
    tag, body = data[:4], data[HEADER:]
    if tag == b"OTTN":
        return body
    if tag == b"OTTX":
        return lzma.decompress(body)
    if tag == b"OTTZ":
        return zlib.decompress(body)
    raise ValueError(f"{path}: cannot read savegame format {tag!r}")


def gamma(data, i):
    """A length of 1 to 5 bytes: (value, position after it)."""
    first = data[i]
    for extra, limit in enumerate((0x80, 0xC0, 0xE0, 0xF0)):
        if first < limit:
            high = first & (0x7F >> extra)
            return (high << (8 * extra)) | int.from_bytes(data[i + 1:i + 1 + extra], "big"), i + 1 + extra
    return int.from_bytes(data[i + 1:i + 5], "big"), i + 5


def read(path):
    """{chunk name: its bytes}."""
    data, i, out = uncompressed(path), 0, {}
    while data[i:i + 4] != END:
        name, kind = data[i:i + 4].decode("ascii"), data[i + 4]
        i += 5
        if kind & 15 == 0:  # one block, its length in the type byte and three more
            size = int.from_bytes(data[i:i + 3], "big") | ((kind >> 4) << 24)
            i += 3
            out[name] = data[i:i + size]
            i += size
        else:  # items, each with its length plus one, ended by a zero
            start = i
            while True:
                size, i = gamma(data, i)
                if size == 0:
                    break
                i += size - 1
            out[name] = data[start:i]
        if i + 4 > len(data):
            raise ValueError(f"{path}: chunk {name} runs past the end")
    if i + 4 != len(data):
        raise ValueError(f"{path}: {len(data) - i - 4} bytes after the last chunk")
    return out


SIZES = {1: 1, 2: 1, 3: 2, 4: 2, 5: 4, 6: 4, 7: 8, 8: 8, 9: 2}  # bytes of each plain field type of a table
STRING = 0x1A


def record(chunk):
    """{field name: its bytes} of a table chunk that holds one record of numbers and strings."""
    size, i = gamma(chunk, 0)
    end, fields = i + size - 1, []
    while chunk[i] != 0:
        kind = chunk[i]
        length, i = gamma(chunk, i + 1)
        fields.append((chunk[i:i + length].decode("ascii"), kind))
        i += length
    size, i = gamma(chunk, end)
    stop, out = i + size - 1, {}
    for name, kind in fields:
        if kind == STRING:
            length, at = gamma(chunk, i)
            length += at - i
        elif kind in SIZES:
            length = SIZES[kind]
        else:
            raise ValueError(f"field {name} has a type this reader does not know: {kind:#x}")
        out[name] = chunk[i:i + length]
        i += length
    if i != stop or chunk[stop:] != b"\0":
        raise ValueError("the table does not hold exactly one record")
    return out


def differing(a, b, ignore=()):
    """Names of the entries of two dictionaries, such as two read savegames, that differ or are in only one."""
    return [name for name in sorted(set(a) | set(b)) if name not in ignore and a.get(name) != b.get(name)]


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    first, second = read(sys.argv[1]), read(sys.argv[2])
    names = differing(first, second)
    print(f"{len(set(first) | set(second))} chunks, different: {names}")
    sys.exit(bool(names))
