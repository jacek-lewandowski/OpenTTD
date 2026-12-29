#!/usr/bin/env python3
"""Read the chunks of a savegame, so that two game states can be compared part by part.

A savegame is read as a stream and each chunk kept as its digest, as three states of a large map do not fit
in memory beside the games that wrote them.

Usage: fork/tools/chunks.py A.sav B.sav    print the chunks that differ; exit status 1 if any does
"""
import hashlib
import io
import lzma
import sys
import zlib

END = b"\0\0\0\0"
HEADER = 8  # compression tag and savegame version
PIECE = 1 << 20  # bytes of the savegame held at a time


class Zlib(io.RawIOBase):
    """The uncompressed bytes of a zlib stream."""

    def __init__(self, file):
        self.file, self.inflate = file, zlib.decompressobj()

    def readable(self):
        return True

    def readinto(self, buffer):
        while not self.inflate.eof:
            data = self.inflate.unconsumed_tail or self.file.read(PIECE)
            if not data:
                raise EOFError("the compressed data end early")
            if out := self.inflate.decompress(data, len(buffer)):
                buffer[:len(out)] = out
                return len(out)
        return 0


def uncompressed(file, path):
    """A stream of what follows the header of a savegame."""
    tag = file.read(HEADER)[:4]
    if tag == b"OTTN":
        return file
    if tag == b"OTTX":
        return io.BufferedReader(lzma.LZMAFile(file), PIECE)
    if tag == b"OTTZ":
        return io.BufferedReader(Zlib(file), PIECE)
    raise ValueError(f"{path}: cannot read savegame format {tag!r}")


def gamma(data, i):
    """A length of 1 to 5 bytes: (value, position after it)."""
    first = data[i]
    for extra, limit in enumerate((0x80, 0xC0, 0xE0, 0xF0)):
        if first < limit:
            high = first & (0x7F >> extra)
            return (high << (8 * extra)) | int.from_bytes(data[i + 1:i + 1 + extra], "big"), i + 1 + extra
    return int.from_bytes(data[i + 1:i + 5], "big"), i + 5


class Chunk:
    """The bytes of one chunk as they arrive: their digest, or the bytes themselves."""

    def __init__(self, stream, whole):
        self.stream, self.whole = stream, bytearray() if whole else None
        self.digest = hashlib.sha256()

    def take(self, size):
        """The next bytes of the savegame, which belong to this chunk."""
        data = b""
        while size > 0:
            data = self.stream.read(min(size, PIECE))
            if not data:
                raise ValueError("the savegame ends inside a chunk")
            size -= len(data)
            self.digest.update(data)
            if self.whole is not None:
                self.whole += data
        return data

    def length(self):
        """A length as #gamma reads it, taken from the stream."""
        head = self.take(1)
        extra = next((n for n, limit in enumerate((0x80, 0xC0, 0xE0, 0xF0)) if head[0] < limit), 4)
        return gamma(head + (self.take(extra) if extra else b""), 0)[0]

    def value(self):
        return self.digest.digest() if self.whole is None else bytes(self.whole)


def read(path, whole=(), last=None):
    """{chunk name: the digest of its bytes}; of the chunks named in whole, the bytes.

    With last, reading stops after that chunk, which saves decompressing the rest of a large savegame.
    """
    out = {}
    with open(path, "rb") as file, uncompressed(file, path) as data:
        while (name := data.read(4)) != END:
            kind = data.read(1)
            if len(name) != 4 or not kind:
                raise ValueError(f"{path}: ends without the end marker")
            name, kind = name.decode("ascii"), kind[0]
            chunk = Chunk(data, name in whole)
            if kind & 15 == 0:  # one block, its length in the type byte and three more
                low = data.read(3)
                if len(low) != 3:
                    raise ValueError(f"{path}: chunk {name} ends inside its length")
                chunk.take(int.from_bytes(low, "big") | ((kind >> 4) << 24))
            else:  # items, each with its length plus one, ended by a zero
                while size := chunk.length():
                    chunk.take(size - 1)
            out[name] = chunk.value()
            if name == last:
                return out
        if rest := len(data.read(PIECE)):
            raise ValueError(f"{path}: at least {rest} bytes after the last chunk")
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


# The field types of a table that hold a number: (bytes, signed). The others are a string (10) and a struct (11).
NUMBERS = {1: (1, True), 2: (1, False), 3: (2, True), 4: (2, False), 5: (4, True), 6: (4, False), 7: (8, True),
           8: (8, False), 9: (2, False)}
STRUCT, LIST = 11, 0x10


def fields(chunk, i):
    """The fields of one header of a table: ([(name, type, the fields of a struct)], position after it)."""
    out = []
    while chunk[i] != 0:
        kind = chunk[i]
        length, i = gamma(chunk, i + 1)
        out.append((chunk[i:i + length].decode("ascii"), kind))
        i += length
    i += 1
    for n, (name, kind) in enumerate(out):
        sub = None
        if kind & ~LIST == STRUCT:
            sub, i = fields(chunk, i)
        out[n] = (name, kind, sub)
    return out, i


def values(chunk, i, header):
    """One record of a table: ({field: number, string, list, or list of records of a struct}, position after it)."""
    out = {}
    for name, kind, sub in header:
        count = None
        if kind & LIST:
            count, i = gamma(chunk, i)
        if kind & ~LIST == 10:
            out[name], i = chunk[i:i + count].decode("utf-8", "replace"), i + count
            continue
        items = []
        for _ in range(1 if count is None else count):
            if sub is not None:
                item, i = values(chunk, i, sub)
            else:
                size, signed = NUMBERS[kind & ~LIST]
                item, i = int.from_bytes(chunk[i:i + size], "big", signed=signed), i + size
            items.append(item)
        out[name] = items[0] if count is None else items
    return out, i


def table(chunk, sparse=False):
    """{index: record} of a table chunk read as whole; 'sparse' for a chunk that stores each record's index."""
    if not chunk:
        return {}
    size, i = gamma(chunk, 0)
    header, _ = fields(chunk, i)
    i += size - 1
    out, index = {}, 0
    while True:
        size, i = gamma(chunk, i)
        if size == 0:
            return out
        stop = i + size - 1
        if size > 1:  # an empty entry stands for an index in use by nothing
            at = i
            if sparse:
                index, at = gamma(chunk, i)
            record_, at = values(chunk, at, header)
            if at != stop:
                raise ValueError("a record of a table does not end where its length says")
            out[index] = record_
        i, index = stop, index + 1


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
