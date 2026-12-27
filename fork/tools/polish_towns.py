#!/usr/bin/env python3
"""Make a town names add-on (NewGRF) with the Polish towns and villages.

The towns are those of the official register of names (PRNG). A village or hamlet is used when the GeoNames dump has it
and the register has an official name close to it. Every name is spelled as in the register: the dump has English names
("Warsaw") and names without their diacritics ("Gostkow"). A town is drawn about TOWN_RATIO times as often as a village.

Inputs, each in a directory that holds nothing else:
  GeoNames, CC BY 4.0:  https://download.geonames.org/export/dump/PL.zip
  Register (GUGiK):     https://opendata.geoportal.gov.pl/prng/PRNG_MIEJSCOWOSCI_GML.zip
nml, outside the repository:
  python3 -m venv <dir> && <dir>/bin/pip install nml==0.9.0

Usage: python3 -I fork/tools/polish_towns.py --geonames PL.zip --register PRNG_MIEJSCOWOSCI_GML.zip
           --nmlc <dir>/bin/nmlc --out <dir>
"""
import argparse
import collections
import hashlib
import io
import math
import pathlib
import subprocess
import sys
import unicodedata
import xml.etree.ElementTree as ET
import zipfile

# GeoNames feature codes of places people live in now. Left out: parts of places (PPLX), abandoned (PPLQ, PPLW) and
# historical ones (PPLH).
POPULATED = {"PPL", "PPLA", "PPLA2", "PPLA3", "PPLA4", "PPLA5", "PPLC", "PPLF", "PPLL", "PPLR", "PPLS"}
REGISTER_NS = "{urn:gugik:specyfikacje:gmlas:panstwowyRejestrNazwGeograficznych:1.0}"
TOWN, VILLAGE = "miasto", "wieś"  # the register's kinds; VILLAGE also stands for every other kind below
# Villages, hamlets and the parts of villages that have a name of their own. Parts of towns ("część miasta") and lone
# buildings (forester's lodges, mountain shelters) are left out.
VILLAGE_KINDS = {VILLAGE, "osada", "kolonia", "przysiółek", "osada leśna", "osiedle"} | {
    f"{kind} {of}" for kind, of in (
        ("część", "wsi"), ("przysiółek", "wsi"), ("kolonia", "wsi"), ("osada", "wsi"), ("osada leśna", "wsi"),
        ("osiedle", "wsi"), ("część", "kolonii"), ("przysiółek", "kolonii"), ("kolonia", "kolonii"),
        ("osada", "kolonii"), ("część", "osady"), ("przysiółek", "osady"), ("kolonia", "osady"), ("osada", "osady"))}
OFFICIAL = "urzędowa"
MAX_KM = 5.0  # how far apart the two sources may put one place
MAX_NAME_CHARS = 31  # MAX_LENGTH_TOWN_NAME_CHARS in the game is 32 and includes the end of the string
TOWN_RATIO = 30
MAX_LIST = 255  # entries in one list of the format
MAX_LISTS = 128  # lists in one add-on, the last one choosing among the others
MAX_WEIGHT = 127
VILLAGE_LIST_WEIGHT = 4  # small enough that a list of towns stays within MAX_WEIGHT

# READ OUTSIDE: savegames keep this ID and, per town, the random bits that pick its name from the lists, and players in
# one network game need the same file. A file with other lists renames the towns of saved games: raise both version
# numbers in nml_source then. No add-on on BaNaNaS had an ID starting "BMP" on 2026-12-26.
GRF_ID = "BMP\\01"
GRF_FILE = "polish_town_names.grf"
STYLE_NAME = "Polskie miasta i wsie (długa lista)"
DESCRIPTION = (
    "{} polskich nazw: {} miast i {} wsi. Miasto losuje się około " + str(TOWN_RATIO) + " razy częściej niż wieś."
    "{{}}Dane: GeoNames (geonames.org), licencja CC BY 4.0 (creativecommons.org/licenses/by/4.0); pisownia nazw: "
    "Państwowy Rejestr Nazw Geograficznych, GUGiK. Nazwy wybrano i przetworzono."
    "{{}}{{}}{} Polish names: {} towns and {} villages. A town is drawn about " + str(TOWN_RATIO) + " times as often "
    "as a village.{{}}Data: GeoNames (geonames.org), licensed CC BY 4.0 (creativecommons.org/licenses/by/4.0); "
    "spelling: the State Register of Geographical Names, GUGiK (Poland). The names were selected and processed."
)

Place = collections.namedtuple("Place", "name alternates lat lon")
Entry = collections.namedtuple("Entry", "name kind lat lon")


def fold(name):
    """A name without case and diacritics."""
    plain = unicodedata.normalize("NFD", name.casefold().replace("ł", "l"))
    return "".join(c for c in plain if not unicodedata.combining(c))


def read_places(lines):
    for line in lines:
        f = line.rstrip("\n").split("\t")
        if f[6] == "P" and f[7] in POPULATED:
            yield Place(f[1], tuple(filter(None, f[3].split(","))), float(f[4]), float(f[5]))


def read_register(stream):
    """The official names of towns and of the VILLAGE_KINDS."""
    entries = []
    for _, element in ET.iterparse(stream):
        if element.tag.rpartition("}")[2] != "NG_NazwaGeograficznaRP":
            continue
        kind = element.findtext(REGISTER_NS + "rodzajObiektu")
        if (kind == TOWN or kind in VILLAGE_KINDS) and element.findtext(REGISTER_NS + "statusNazwy") == OFFICIAL:
            lat, lon = element.findtext(f".//{REGISTER_NS}wspolrzedneGeograficzne").split()
            entries.append(Entry(element.findtext(REGISTER_NS + "nazwaGlowna"), kind, float(lat), float(lon)))
        element.clear()
    return entries


def distance_km(a, b):
    east = (a.lon - b.lon) * math.cos(math.radians((a.lat + b.lat) / 2))
    return 111.2 * math.hypot(a.lat - b.lat, east)


def settle(places, entries):
    """The names to use, as (towns, villages): every town, and the official names the places settle to."""
    exact, folded = collections.defaultdict(list), collections.defaultdict(list)
    real = set()
    for e in entries:
        if len(e.name) > MAX_NAME_CHARS:
            continue
        exact[e.name].append(e)
        folded[fold(e.name)].append(e)
        if e.kind == TOWN:
            real.add(e.name)
    villages = set()
    for place in places:
        found = list(folded.get(fold(place.name), []))
        for name in (place.name, *place.alternates):
            found += exact.get(name, [])
        near = [(distance_km(place, e), e.name) for e in found]
        if near:
            km, name = min(near)
            if km <= MAX_KM:
                villages.add(name)
    return real, villages - real


def split(names):
    """Lists of at most MAX_LIST names whose sizes differ by one at most."""
    count = math.ceil(len(names) / MAX_LIST)
    return [names[i * len(names) // count:(i + 1) * len(names) // count] for i in range(count)]


def build_blocks(real, villages):
    """The lists of the add-on as (weight, names). Each name in a list is equally likely."""
    town_lists, village_lists = split(sorted(real)), split(sorted(villages))
    if len(town_lists) + len(village_lists) > MAX_LISTS - 1:
        sys.exit(f"{len(real)} towns and {len(villages)} villages do not fit in one add-on")
    per_village = VILLAGE_LIST_WEIGHT / (len(villages) / len(village_lists))
    weight = round(per_village * TOWN_RATIO * len(real) / len(town_lists))
    if not 0 < weight <= MAX_WEIGHT:
        sys.exit(f"a list of towns would need the weight {weight}")
    return [(weight, n) for n in town_lists] + [(VILLAGE_LIST_WEIGHT, n) for n in village_lists]


def shares(weights):
    """How likely the game is to take each entry of a list: it scales random bits, as nml counts them, to the total."""
    total = sum(weights)
    values = 1 << max(1, (total - 1).bit_length())
    result, high = [], total
    for w in weights:  # the game counts down from the total
        result.append((-(-high * values // total) - -(-(high - w) * values // total)) / values)
        high -= w
    return result


def name_odds(blocks):
    """The probability of each name in one draw."""
    odds = {}
    for share, (_, names) in zip(shares([w for w, _ in blocks]), blocks):
        for name, inner in zip(names, shares([1] * len(names))):
            odds[name] = share * inner
    return odds


def quote(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def nml_source(blocks):
    out = [f'grf {{\n\tgrfid: "{GRF_ID}";\n\tname: string(STR_GRF_NAME);\n\tdesc: string(STR_GRF_DESC);\n'
           "\tversion: 1;\n\tmin_compatible_version: 1;\n}\n"]
    for i, (_, names) in enumerate(blocks):
        entries = ",\n".join(f"\t\ttext({quote(n)}, 1)" for n in names)
        out.append(f"town_names(list_{i}) {{\n\t{{\n{entries}\n\t}}\n}}\n")
    refs = ",\n".join(f"\t\ttown_names(list_{i}, {w})" for i, (w, _) in enumerate(blocks))
    out.append(f"town_names {{\n\tstyles: string(STR_STYLE);\n\t{{\n{refs}\n\t}}\n}}\n")
    return "".join(out)


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read_member(path, suffix, read):
    """Run read on the one file of the zip with that suffix."""
    with zipfile.ZipFile(path) as z:
        member, = [n for n in z.namelist() if n.endswith(suffix) and "readme" not in n.lower()]
        with z.open(member) as f:
            return read(f)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--geonames", type=pathlib.Path, required=True, help="PL.zip of GeoNames")
    p.add_argument("--register", type=pathlib.Path, required=True, help="PRNG_MIEJSCOWOSCI_GML.zip of GUGiK")
    p.add_argument("--nmlc", type=pathlib.Path, required=True, help="nml 0.9.0's compiler")
    p.add_argument("--out", type=pathlib.Path, required=True, help="directory for the add-on and its source")
    args = p.parse_args()

    for path in (args.geonames, args.register):
        print(f"{path.name} sha256 {sha256(path)}")
    places = read_member(args.geonames, "PL.txt",
                         lambda f: list(read_places(io.TextIOWrapper(f, encoding="utf-8"))))
    entries = read_member(args.register, ".xml", read_register)
    real, villages = settle(places, entries)
    print(f"GeoNames: {len(places)} populated places, {len({x.name for x in places})} different names")
    print(f"register: {len(entries)} official names of the kinds used")
    print(f"settled: {len(real)} towns, {len(villages)} villages, {len(real) + len(villages)} names")

    blocks = build_blocks(real, villages)
    odds = name_odds(blocks)
    town_share = sum(odds[n] for n in real)
    print(f"lists: {len(blocks)}, weights {sorted({w for w, _ in blocks})}; a draw is a town with probability "
          f"{town_share:.3f}; a town is {town_share / len(real) / ((1 - town_share) / len(villages)):.1f} times as "
          "likely as a village")

    build = args.out / "build"
    (build / "lang").mkdir(parents=True, exist_ok=True)
    description = DESCRIPTION.format(*[len(real) + len(villages), len(real), len(villages)] * 2)
    (build / "lang" / "english.lng").write_text(
        f"##grflangid 0x01\nSTR_GRF_NAME   :{STYLE_NAME}\nSTR_STYLE      :{STYLE_NAME}\n"
        f"STR_GRF_DESC   :{description}\n", encoding="utf-8")
    source = build / "polish_town_names.nml"
    source.write_text(nml_source(blocks), encoding="utf-8")
    (args.out / "names.txt").write_text(
        "".join(f"{n}\t{TOWN if n in real else VILLAGE}\n" for n in sorted(real | villages)), encoding="utf-8")
    subprocess.run([args.nmlc.resolve(), "--lang-dir=lang", f"--grf={(args.out / GRF_FILE).resolve()}", source.name],
                   cwd=build, check=True)
    print(f"{args.out / GRF_FILE}: {(args.out / GRF_FILE).stat().st_size} bytes, sha256 {sha256(args.out / GRF_FILE)}")


if __name__ == "__main__":
    main()
