#!/usr/bin/env python3
"""Check how polish_towns.py cleans names and weighs towns against villages, on a few named places.

The places are copied from the GeoNames dump and the register of names, so no download is needed.

Usage: python3 -I fork/tools/polish_towns_check.py
"""
import importlib.util
import io
import pathlib
import sys

sys.dont_write_bytecode = True
SPEC = importlib.util.spec_from_file_location("polish_towns", pathlib.Path(__file__).with_name("polish_towns.py"))
towns = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(towns)

failed = []


def check(name, got, expected):
    print(f"polish_towns_check {name}: {'OK' if got == expected else 'FAILED'}", flush=True)
    if got != expected:
        failed.append(name)
        print(f"  got {got!r}, expected {expected!r}")


def place(name, lat, lon, code="PPL", alternates="", feature="P"):
    """A line of the GeoNames dump, with only the columns that are read filled in."""
    return "\t".join(["1", name, name, alternates, str(lat), str(lon), feature, code] + [""] * 11) + "\n"


def register(*entries):
    """The register's XML with (name, kind, status, latitude, longitude) entries."""
    ns = "urn:gugik:specyfikacje:gmlas:panstwowyRejestrNazwGeograficznych:1.0"
    body = "".join(
        f"<featureMember><rng:NG_NazwaGeograficznaRP><rng:nazwaGlowna>{n}</rng:nazwaGlowna>"
        f"<rng:statusNazwy>{s}</rng:statusNazwy><rng:rodzajObiektu>{k}</rng:rodzajObiektu>"
        f"<rng:reprezentacjaObiektu><rng:wspolrzedneGeograficzne>{a} {o}</rng:wspolrzedneGeograficzne>"
        f"</rng:reprezentacjaObiektu></rng:NG_NazwaGeograficznaRP></featureMember>"
        for n, k, s, a, o in entries)
    return io.BytesIO(f'<c xmlns:rng="{ns}">{body}</c>'.encode())


def settle(places, *entries):
    real, villages = towns.settle(towns.read_places(places), towns.read_register(register(*entries)))
    return sorted(real), sorted(villages)


WARSAW = ("Warszawa", "miasto", "urzędowa", 52.22983, 21.01173)
GOSTKOW = ("Gostków", "wieś", "urzędowa", 50.84194, 16.10495)

check("English name replaced by the official one",
      settle([place("Warsaw", 52.22977, 21.01178, "PPLC", "Varsovie,Warschau,Warszawa")], WARSAW),
      (["Warszawa"], []))
check("stripped diacritics restored", settle([place("Gostkow", 50.84407, 16.10079)], GOSTKOW), ([], ["Gostków"]))
check("name the register does not have is dropped",
      settle([place("Zodenen", 54.38306, 20.45639)], GOSTKOW), ([], []))
check("same name far away does not settle", settle([place("Gostkow", 52.88, 20.6)], GOSTKOW), ([], []))
check("nearer of two spellings wins",
      settle([place("Laka", 50.0, 20.0)], ("Łąka", "wieś", "urzędowa", 50.001, 20.0),
             ("Łaka", "wieś", "urzędowa", 50.03, 20.0)),
      ([], ["Łąka"]))
for code in ("PPLX", "PPLQ", "PPLH", "PPLW"):
    check(f"{code} is left out", settle([place("Gostków", 50.84407, 16.10079, code)], GOSTKOW), ([], []))
check("a feature that is no populated place is left out",
      settle([place("Gostków", 50.84407, 16.10079, "STM", feature="H")], GOSTKOW), ([], []))
for kind in ("część wsi", "przysiółek wsi", "osada"):
    check(f"a place the register calls {kind} is used",
          settle([place("Gostków", 50.84407, 16.10079)], (GOSTKOW[0], kind, "urzędowa") + GOSTKOW[3:]),
          ([], ["Gostków"]))
for kind in ("część miasta", "schronisko turystyczne"):
    check(f"a place the register calls {kind} is left out",
          settle([place("Gostków", 50.84407, 16.10079)], (GOSTKOW[0], kind, "urzędowa") + GOSTKOW[3:]), ([], []))
check("official name found among the dump's other names",
      settle([place("Gostkau", 50.84407, 16.10079, alternates="Gostkau,Gostków")], GOSTKOW), ([], ["Gostków"]))
check("every official town is used, even one the dump does not have",
      settle([], ("Miasteczko Śląskie", "miasto", "urzędowa", 50.49024, 18.92222)), (["Miasteczko Śląskie"], []))
check("unofficial name is left out",
      settle([place("Gostków", 50.84407, 16.10079)], (GOSTKOW[0], "wieś", "niestandaryzowana") + GOSTKOW[3:]), ([], []))
LONG = "A" * (towns.MAX_NAME_CHARS + 1)
check("name too long for the game is left out",
      settle([place(LONG, 50.0, 20.0)], (LONG, "wieś", "urzędowa", 50.0, 20.0)), ([], []))
check("a name shared by a town and a village counts once, as the town",
      settle([place("Gostków", 50.84407, 16.10079), place("Gostków", 52.0, 21.0)], GOSTKOW,
             ("Gostków", "miasto", "urzędowa", 52.0, 21.0)),
      (["Gostków"], []))

# The sizes the real data gives, roughly: the odds are computed with the game's arithmetic.
blocks = towns.build_blocks([f"T{i}" for i in range(1000)], [f"V{i}" for i in range(30000)])
odds = towns.name_odds(blocks)
check("every name can be drawn", sum(1 for p in odds.values() if p > 0), 31000)
real = sum(p for n, p in odds.items() if n[0] == "T")
ratio = (real / 1000) / ((1 - real) / 30000)
check("a town is about 30 times as likely as a village", 27 <= ratio <= 33, True)
check("no list is longer than the format holds", max(len(names) for _, names in blocks) <= 255, True)
check("lists fit the format", len(blocks) + 1 <= 128, True)

sys.exit(1 if failed else 0)
