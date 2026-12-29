#!/usr/bin/env python3
"""The recolouring tables and the new pictures of the underground view in openttd.grf, the two signs in front of a
station's name included, which go into the game's font (chars.nfo).

Usage: fork/tools/underground_tables.py --gfx <dir> [--write | --check | --pictures] [--grf <file>]

--write (default) rewrites the generated sources in media/baseset/openttd/: underground.png and the
marked parts of palette.nfo, openttdgui.nfo and chars.nfo. openttd.grf is then rebuilt from them with grfcodec
(fork/tools/README.md). --check compares the six tables of a built grf, --pictures its pictures.

<dir> holds ogfx1_base.grf and ogfxe_extra.grf of OpenGFX 8.0 (README of the approved prototype).
The third input, openttd.grf as it was before the underground, comes from git, so the result does
not depend on the file this script leads to. Nothing is tuned here: the tables and the lines are
those of the prototype's kit, which is imported, not copied.
"""
import argparse
import hashlib
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCES = ROOT / "media/baseset/openttd"
PROTOTYPE = ROOT / "docs/fork/specs/2026-12-24-underground-stations-prototype"
SHEET = "underground.png"

# The last commit whose openttd.grf has none of this; the kit reads that file.
BEFORE_COMMIT = "d83afed572"
INPUTS = {
    "ogfx1_base.grf": "f8201e87c7210493aaf525993013dc94dd4b7a801c4bb27df47544786bf8eaa9",
    "ogfxe_extra.grf": "6472d934f15210dc4ad03acaad12d1e2717f4f5f836495cdd78bfc45fcbb0adb",
    "openttd.grf": "b96cdc70ccabe75479aecb30b46d593c6189b7cbe04cd52fa726963c54c13b96",
}

GUI_BEFORE = 192  # OPENTTD_SPRITE_COUNT before the underground; our pictures follow
# The characters of the two signs, SCC_SIGN_UNDERGROUND and SCC_SIGN_SURFACE of src/table/control_codes.h.
SIGNS = {"U": 0xE201, "S": 0xE202}
FONT_NORMAL, FONT_SMALL = 0, 1
ANIMATED = range(227, 255)  # colour numbers the game cycles through (DoPaletteAnimations)
TABLE_NAMES = ("map dark", "map bare and dark", "map grey and dark", "map patch", "shape glass", "shape lines")

BEGIN = "// BEGIN underground: written by fork/tools/underground_tables.py\n"
END = "// END underground\n"

# Corner heights (N, W, S, E) in the order of SlopeToSpriteOffset: 0..14, then steep N, S, W, E.
SLOPES = [(s >> 3 & 1, s & 1, s >> 1 & 1, s >> 2 & 1) for s in range(15)] + [(2, 1, 0, 1), (0, 1, 2, 1), (1, 2, 1, 0), (1, 0, 1, 2)]
DIAG_DIRS = ((-1, 0), (0, 1), (1, 0), (0, -1))  # NE, SE, SW, NW as steps of (x, y)


def load_kit(gfx, scratch):
    """Import the prototype's kit from a copy that has the graphics beside it, where it looks."""
    scratch = pathlib.Path(scratch)
    shutil.copytree(PROTOTYPE / "kit", scratch / "kit")
    (scratch / "gfx").mkdir()
    before = subprocess.run(["git", "-C", str(ROOT), "show", f"{BEFORE_COMMIT}:media/baseset/openttd.grf"],
                            check=True, capture_output=True).stdout
    for name, sha in INPUTS.items():
        data = before if name == "openttd.grf" else (pathlib.Path(gfx) / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != sha:
            sys.exit(f"{name}: not the file the prototype was made with")
        (scratch / "gfx" / name).write_bytes(data)
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(scratch / "kit"))
    import draw, engine, grf, names
    from variants import ghosts, plan
    return {"draw": draw, "engine": engine, "grf": grf, "names": names, "ghosts": ghosts, "plan": plan}


def make_tables(kit):
    """The six tables, in the order of the palette sprites after the all-black one."""
    engine, plan, ghosts = kit["engine"], kit["plan"], kit["ghosts"]
    dark = list(plan.DARK)
    bare = [dark[engine.TO_BARE[i]] for i in range(256)]
    grey = [dark[engine.NEWSPAPER[i]] for i in range(256)]
    # The prototype fills the patch with one grey and darkens the whole picture afterwards.
    patch = [0] + [dark[6]] * 255
    tables = [dark, bare, grey, patch, list(ghosts.GLASS), list(ghosts.DETAIL)]
    broken = broken_rules(tables, ghosts)
    if broken:
        sys.exit("\n".join(broken))
    return tables


def broken_rules(tables, ghosts):
    """Rules of the spec's contract "The tables"."""
    broken = []
    for name, table in zip(TABLE_NAMES, tables):
        if len(table) != 256 or table[0] != 0:
            broken.append(f"{name}: not 256 numbers, or 0 does not stay 0")
        if any(c in ANIMATED for c in table):
            broken.append(f"{name}: gives an animated colour")
        if name != "shape lines" and 0 in table[1:]:
            broken.append(f"{name}: leaves a colour out")
    if len(tables) == len(TABLE_NAMES) and not set(tables[4][1:]) <= set(ghosts.GLASSES):
        broken.append("shape glass: gives a colour that is no grey or blue-grey")
    return broken


class Recorder:
    """A view of the kit that keeps the lines it is asked to draw instead of painting a world."""

    def __init__(self, kit, corners=None):
        engine = kit["engine"]
        scene = type("Scene", (), {})()
        scene.centre = (0, 0)
        scene.ramp_tiles = lambda ramp: [(0, 0)]
        scene.height = lambda x, y: 0
        self.lines = []
        self.view = engine.View(scene, 0, 0, 1)  # level 1 is flat: the kit asks for no slope
        self.view.ox = self.view.oy = 0
        self.view.line = lambda points, colour, width=1: self.lines.append((points, colour, width))
        self.view.put_at = lambda *args, **kwargs: None
        if corners:  # a sloped tile of the surface, steep ones included
            diamond = self.view.diamond_points
            self.view.diamond_points = lambda x, y, inset=0, **ignored: diamond(x, y, None, corners, inset)


def paint(lines):
    """Draw recorded lines; returns (picture of colour numbers, x offset, y offset) from (0, 0)."""
    canvas = Image.new("L", (192, 160), 0)
    pen = ImageDraw.Draw(canvas)
    for points, colour, width in lines:
        pen.line([(x + 96, y + 64) for x, y in points], fill=colour, width=width)
    box = canvas.getbbox()
    return canvas.crop(box), box[0] - 96, box[1] - 64


def make_marks(kit):
    """Picture 3: the lines of a ramp and of the ramp tool, in the order of their sprite numbers."""
    draw = kit["draw"]

    def ramp(direction, part):
        rec = Recorder(kit)
        r = {"d": direction, "kind": "rail", "n": 1, "mouth": (0, 0)}
        getattr(draw, part)(rec.view, r)
        return rec.lines

    # ramp_arrows: four lines of the arrow, two of the yellow bar, two of the white bar. The ramp
    # descends along its direction, so the arrow and the yellow bar face the other way.
    arrows, mouth_bars, plane_bars = {}, {}, {}
    for d in DIAG_DIRS:
        up = (-d[0], -d[1])
        lines = ramp(d, "ramp_arrows")
        assert len(lines) == 8
        arrows[up], mouth_bars[up], plane_bars[d] = lines[:4], lines[4:6], lines[6:]
    marks = [paint(part[d]) for part in (arrows, mouth_bars, plane_bars) for d in DIAG_DIRS]

    marks += [paint(ramp(DIAG_DIRS[i], "ramp_floor")) for i in (2, 1)]  # side lines, along x and along y

    # The raise and lower arrows stand at a corner: take those of the N corner, shifted to (0, 0).
    for kind, d in (("raise", (-1, 0)), ("lower", (1, 0))):
        rec = Recorder(kit)
        draw.mark(rec.view, kind, 0, 0, d)
        corner = [line for line in rec.lines[1:] if all(abs(x) <= 3 for x, _ in line[0])]
        assert len(corner) == 2  # shaft and head
        marks.append(paint(corner))

    for corners in SLOPES:
        rec = Recorder(kit, corners)
        draw.mark(rec.view, "blocked", 0, 0, None)
        marks.append(paint(rec.lines))
    return marks


def icon(name):
    image = Image.open(PROTOTYPE / "ikony" / f"{name}.png")
    return Image.frombytes("L", image.size, image.tobytes())


def make_pictures(kit):
    """Every new picture as [(image, x offset, y offset, zoom)], in the order of the sprite numbers."""
    drawn = [[(icon(f"{name}1x"), 0, 0, "normal"), (icon(f"{name}2x"), 0, 0, "zi2")]
             for name in ("C_", "1_", "kursor_1_")]
    return drawn + [[(image, x, y, "normal")] for image, x, y in make_marks(kit)]


def with_shadow(mask, step):
    """A sign as the game's font keeps it: colour 1 for the text's, 2 for its shadow down and right."""
    image = Image.new("L", (mask.width + step, mask.height + step), 0)
    image.paste(2, (step, step), mask)
    image.paste(1, (0, 0), mask)
    return image


def make_signs(kit):
    """Picture 4: {(sign, font size): [(image, x offset, y offset, zoom)]} from variant 1 of the kit.

    A sign beside normal text carries its shadow, as every letter of that font, and stands one pixel down, where the
    prototype draws it. The small font has no shadows of its own: the game draws a string twice for one.
    """
    signs = {}
    for which in SIGNS:
        for size, small in ((FONT_NORMAL, False), (FONT_SMALL, True)):
            images = []
            for double, zoom in ((False, "normal"), (True, "zi2")):
                mask = kit["names"].PICTURES[1][(which, small, double)]
                scale = 2 if double else 1
                image = with_shadow(mask, 0 if small else scale)
                images.append((image, 0, 0 if small else scale, zoom))
            signs[which, size] = images
    return signs


def replace_block(text, body):
    """Put the generated lines where the markers are, or at the end."""
    block = BEGIN + body + END
    if BEGIN in text:
        return text[:text.index(BEGIN)] + block + text[text.index(END) + len(END):]
    return text + block


def write(kit):
    tables = make_tables(kit)
    pictures = make_pictures(kit)

    palette = (SOURCES / "palette.nfo").read_text()
    palette, found = re.subn(r"05 18 [0-9A-F]{2}\n", f"05 18 {1 + len(tables):02X}\n", palette)
    assert found == 1
    body = ""
    for name, table in zip(TABLE_NAMES, tables):
        rows = ["\t " + " ".join(f"{c:02X}" for c in table[i:i + 32]) for i in range(0, 256, 32)]
        body += f"// {name}\n   -1 * 0\t 00\n" + "\n".join(rows) + "\n"
    (SOURCES / "palette.nfo").write_text(replace_block(palette, body))

    # The palette of the other GUI pictures, so grfcodec takes the colour numbers as they are.
    colours = Image.open(SOURCES / "openttdgui.png").getpalette()
    sheet = Image.new("P", (512, 1024), 0)
    sheet.putpalette(colours)
    x = y = row = 0

    def place(sprite):
        """Paste one sprite's images into the sheet; returns the lines of its .nfo."""
        nonlocal x, y, row
        lines = ""
        for n, (image, xofs, yofs, zoom) in enumerate(sprite):
            if x + image.width > sheet.width:
                x, y, row = 0, y + row + 2, 0
            sheet.paste(Image.frombytes("P", image.size, image.tobytes()), (x, y))
            lead = "   -1" if n == 0 else "    |"
            lines += f"{lead} sprites/{SHEET} 8bpp {x:4} {y:4} {image.width:3} {image.height:3} {xofs:3} {yofs:3} {zoom}\n"
            x, row = x + image.width + 2, max(row, image.height)
        return lines

    body = "".join(place(sprite) for sprite in pictures)

    # Action 0x12: one character of one font size each, followed by its sprite.
    chars = ""
    for (which, size), sprite in make_signs(kit).items():
        code = SIGNS[which]
        chars += f"   -1 * 6\t 12 01 {size:02X} 01 {code & 0xFF:02X} {code >> 8:02X}\n" + place(sprite)
    (SOURCES / "chars.nfo").write_text(replace_block((SOURCES / "chars.nfo").read_text(), chars))
    sheet.crop((0, 0, sheet.width, y + row)).save(SOURCES / SHEET)

    gui = (SOURCES / "openttdgui.nfo").read_text()
    gui, found = re.subn(r"05 15 \\b \d+ //", f"05 15 \\\\b {GUI_BEFORE + len(pictures)} //", gui)
    assert found == 1
    (SOURCES / "openttdgui.nfo").write_text(replace_block(gui, body))
    print(f"written: {len(tables)} tables, {len(pictures)} pictures (OPENTTD_SPRITE_COUNT {GUI_BEFORE + len(pictures)})")


def action5_sprites(kit, path, feature):
    """The sprites that follow the Action 5 of one type in a built grf, and the count it declares."""
    grf = kit["grf"]
    records, data = grf._read(str(path))
    for i, (info, body) in enumerate(records):
        if info == 0xFF and body[:1] == b"\x05" and body[1] & 0x7F == feature:
            count, _ = grf._ext(body, 2)
            return count, [grf._entry(record, data) for record in records[i + 1:i + 1 + count]]
    sys.exit(f"{path}: no Action 5 of type {feature:#x}")


def check_tables(kit, path):
    tables = make_tables(kit)
    count, sprites = action5_sprites(kit, path, 0x18)
    wrong = [] if count == 1 + len(tables) else [f"palette block holds {count} sprites, not {1 + len(tables)}"]
    found = [list(body[1:257]) for kind, body in sprites[1:] if kind == "pseudo"]
    wrong += broken_rules(found, kit["ghosts"])
    for name, expected, got in zip(TABLE_NAMES, tables, found + [[]] * len(tables)):
        differ = [i for i in range(256) if got[i:i + 1] != [expected[i]]]
        if differ:
            wrong.append(f"{name}: {len(differ)} numbers differ from the prototype's, the first at {differ[0]}")
    if not wrong:
        print(f"ok: {len(found)} tables of 256 numbers equal the prototype's and obey the rules")
    return wrong


def pixels(image, xofs, yofs):
    """The visible pixels by position from the sprite's origin, so that cropping does not matter."""
    return {(x + xofs, y + yofs): c for y in range(image.height) for x in range(image.width)
            if (c := image.getpixel((x, y))) != 0}


def check_pictures(kit, path):
    grf = kit["grf"]
    pictures = make_pictures(kit)
    count, sprites = action5_sprites(kit, path, 0x15)
    if count != GUI_BEFORE + len(pictures):
        return [f"GUI block holds {count} sprites, not {GUI_BEFORE + len(pictures)}"]
    wrong, compared = [], 0
    for n, (sprite, (kind, variants)) in enumerate(zip(pictures, sprites[GUI_BEFORE:])):
        for image, xofs, yofs, zoom in sprite:
            level = {"normal": 0, "zi2": 2}[zoom]  # zoom byte of a sprite in a container 2 grf
            # The kit decodes only the normal zoom level, so the wanted one is relabelled as that.
            same_zoom = [bytes([v[0], 0]) + v[2:] for v in variants if v[1] == level] if kind == "real" else []
            got = grf._decode(same_zoom)
            compared += 1
            if got is None:
                wrong.append(f"sprite {GUI_BEFORE + n} {zoom}: missing")
                continue
            w, h, gx, gy, data = got
            if pixels(Image.frombytes("L", (w, h), data), gx, gy) != pixels(image, xofs, yofs):
                wrong.append(f"sprite {GUI_BEFORE + n} {zoom}: pixels differ")
    if not wrong:
        print(f"ok: {compared} images of {len(pictures)} sprites equal the prototype's")
    return wrong


def check_signs(kit, path):
    """The two signs as the game's font gets them from a built grf."""
    grf = kit["grf"]
    records, data = grf._read(str(path))
    signs = make_signs(kit)
    wrong, compared = [], 0
    for (which, size), sprite in signs.items():
        code = SIGNS[which]
        head = bytes([0x12, 1, size, 1, code & 0xFF, code >> 8])
        found = [i for i, (info, body) in enumerate(records) if info == 0xFF and body == head]
        if len(found) != 1:
            wrong.append(f"sign {which} size {size}: defined {len(found)} times")
            continue
        kind, variants = grf._entry(records[found[0] + 1], data)
        for image, xofs, yofs, zoom in sprite:
            level = {"normal": 0, "zi2": 2}[zoom]
            got = grf._decode([bytes([v[0], 0]) + v[2:] for v in variants if v[1] == level] if kind == "real" else [])
            compared += 1
            if got is None:
                wrong.append(f"sign {which} size {size} {zoom}: missing")
            elif pixels(Image.frombytes("L", got[:2], got[4]), got[2], got[3]) != pixels(image, xofs, yofs):
                wrong.append(f"sign {which} size {size} {zoom}: pixels differ")
    if not wrong:
        print(f"ok: {compared} images of {len(signs)} signs of the font equal the prototype's")
    return wrong


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--gfx", required=True)
    parser.add_argument("--grf", default=ROOT / "media/baseset/openttd.grf")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--write", action="store_true")
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--pictures", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as scratch:
        kit = load_kit(args.gfx, scratch)
        if not (args.check or args.pictures):
            write(kit)
            return 0
        wrong = check_tables(kit, args.grf) if args.check else check_pictures(kit, args.grf) + check_signs(kit, args.grf)
    print("\n".join(wrong), end="\n" if wrong else "")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
