"""Parse chord symbols from every corpus dialect into canonical chords.

All dialects go through one core: a symbol becomes a set of *named* intervals (degree +
alteration, so #9 and b3 stay distinct), and `classify` maps that set onto our quality and
extensions. Harte (`C:min7(9)/b3`) has its own exact grammar; symbol dialects (iReal, Weimar,
music21, ABC, Chordonomicon, generic lead sheet) are normalised by a small dialect step and
then read by one shared suffix scanner.

`parse_chord` returns a `ParsedChord` with *absolute* pitch classes, or `None` for "no
chord" (N, NC). Anything else it cannot read raises `ChordParseError`; callers count those
per dataset (strict mode).
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from enum import StrEnum

from ml.core.chord import Chord, Extension, Quality

E = Extension
Q = Quality

NOTE_PC = {"C": 0, "D": 2, "E": 4, "F": 5, "G": 7, "A": 9, "B": 11}
# Semitones of each natural degree above the root.
DEGREE_SEMITONES = {1: 0, 2: 2, 3: 4, 4: 5, 5: 7, 6: 9, 7: 11, 9: 14, 11: 17, 13: 21}

Interval = tuple[int, int]  # (degree, alteration), e.g. (3, -1) = minor third, (9, 1) = #9


class ChordParseError(ValueError):
    pass


class Dialect(StrEnum):
    HARTE = "harte"
    IREAL = "ireal"
    LEADSHEET = "leadsheet"  # generic: Cmaj7, C-7, Cm7b5, CΔ, C7(#9), Cø ...
    CHORDONOMICON = "chordonomicon"  # Harte-ish shorthands, 's' for sharp: Csmin, Fs7/Gs
    WEIMAR = "weimar"  # Cj7, C-7, C79b, C7911#, Csus7
    M21 = "m21"  # music21 lead sheet: '-' is a flat after the root (B-7 = Bb7)
    ABC = "abc"  # music21 ABC: lowercase roots allowed, '+'/'-' accidentals in the bass
    JAZZCORPUS = "jazzcorpus"  # CM7, Cm7, C%7 (half-dim), Co7, Caug7, Csus4,7


@dataclass(frozen=True, slots=True)
class ParsedChord:
    """A chord with absolute pitch classes (C = 0)."""

    root: int
    quality: Quality
    extensions: tuple[Extension, ...]
    bass: int | None  # absolute pitch class of the bass, None for root position

    def to_chord(self, tonic: int, duration: int | None = None) -> Chord:
        """Make it key-relative to `tonic`."""
        bass = None if self.bass is None else (self.bass - tonic) % 12
        return Chord((self.root - tonic) % 12, self.quality, self.extensions, bass, duration)

    def transposed(self, semitones: int) -> ParsedChord:
        bass = None if self.bass is None else (self.bass + semitones) % 12
        return ParsedChord((self.root + semitones) % 12, self.quality, self.extensions, bass)


# --------------------------------------------------------------------------------------
# Core: named intervals -> (quality, extensions)


def classify(names: set[Interval]) -> tuple[Quality, tuple[Extension, ...]]:
    """Map a set of named intervals (root implied) onto a canonical quality + extensions.

    Rules (ADR 0005): the third, fifth, seventh and sixth pick the quality; whatever is left
    becomes extensions. b5 on a non-diminished chord is #11, #5 on a seventh chord is b13,
    a 6 on a seventh chord is 13, a 2/4 next to a third is an add9/add11.
    """
    s = set(names)
    s.discard((1, 0))
    has = s.__contains__
    exts: set[Extension] = set()

    def take(*ivs: Interval) -> bool:
        found = any(has(i) for i in ivs)
        for i in ivs:
            s.discard(i)
        return found

    maj3 = take((3, 0))
    min3 = take((3, -1))
    if maj3 and min3:  # a split third: treat the "minor third" as #9
        exts.add(E.S9)
        min3 = False
    b7, m7, bb7 = take((7, -1)), take((7, 0)), take((7, -2))
    seventh = "b7" if b7 else "M7" if m7 else None
    sixth = take((6, 0))
    p5, d5, a5 = take((5, 0)), take((5, -1)), take((5, 1))
    del p5

    quality: Quality
    if maj3:
        if seventh == "b7":
            quality = Q.DOM7
        elif seventh == "M7":
            quality = Q.MAJ7
        elif sixth or bb7:
            quality, sixth = Q.MAJ6, False
        elif a5:
            quality, a5 = Q.AUG, False
        else:
            quality = Q.MAJ
    elif min3:
        if d5 and (bb7 or (sixth and not seventh)):
            quality, d5, sixth = Q.DIM7, False, False
        elif d5 and seventh == "b7":
            quality, d5 = Q.M7B5, False
        elif d5 and seventh is None:
            quality, d5 = Q.DIM, False
        elif seventh == "b7":
            quality = Q.MIN7
        elif seventh == "M7":
            quality = Q.MINMAJ7
        elif sixth or bb7:
            quality, sixth = Q.MIN6, False
        else:
            quality = Q.MIN
    else:  # no third: sus or power
        sus4 = take((4, 0)) or (seventh is not None and take((11, 0)))
        sus2 = not sus4 and take((2, 0))
        if sus4 or sus2:
            if seventh == "b7":
                quality = Q.DOM7SUS4
                if sus2:
                    exts.add(E.N9)
            elif seventh == "M7":
                quality = Q.MAJ7
                exts.add(E.N11 if sus4 else E.N9)
            else:
                quality = Q.SUS4 if sus4 else Q.SUS2
        elif seventh == "b7":
            quality = Q.DOM7SUS4 if has((11, 0)) or has((9, 0)) else Q.DOM7
        elif seventh == "M7":
            quality = Q.MAJ7
        else:
            quality = Q.POWER
        if sixth and quality in (Q.SUS4, Q.SUS2, Q.POWER):
            # C6sus / C(no3)6: closest is a 13 colour on a sus chord
            exts.add(E.N13)
            sixth = False

    if d5:
        exts.add(E.S11)
    if a5:
        exts.add(E.B13)
    if sixth:  # a 6 on a seventh chord is a 13
        exts.add(E.N13)
    for iv, ext in (
        ((9, -1), E.B9), ((2, -1), E.B9), ((9, 0), E.N9), ((2, 0), E.N9), ((9, 1), E.S9),
        ((11, 0), E.N11), ((4, 0), E.N11), ((11, 1), E.S11), ((4, 1), E.S11),
        ((13, -1), E.B13), ((6, -1), E.B13), ((13, 0), E.N13),
    ):  # fmt: skip
        if take(iv):
            exts.add(ext)
    if s:
        raise ChordParseError(f"cannot place intervals {sorted(s)}")
    if quality is Q.POWER:
        exts.clear()
    if quality in (Q.MAJ, Q.MIN, Q.MAJ6, Q.MIN6) and E.N13 in exts and not seventh:
        exts.discard(E.N13)  # C(13) without a 7th is just a 6th; keep it simple
        quality = Q.MAJ6 if quality in (Q.MAJ, Q.MAJ6) else Q.MIN6
    return quality, tuple(exts)


def _make(root: int, names: set[Interval], bass: int | None) -> ParsedChord:
    quality, exts = classify(names)
    probe = Chord(0, quality, exts)  # canonicalise extensions
    return ParsedChord(root % 12, probe.quality, probe.extensions, bass)


# --------------------------------------------------------------------------------------
# Notes


def _accidental_value(acc: str, flat: str = "b", sharp: str = "#") -> int:
    v = 0
    for ch in acc:
        if ch in flat:
            v -= 1
        elif ch in sharp:
            v += 1
        else:
            raise ChordParseError(f"bad accidental {acc!r}")
    return v


_ROOT = re.compile(r"([A-Ga-g])((?:bb|##|b|#|♭|♯)?)")


def _root(sym: str, flats: str = "b♭", sharps: str = "#♯") -> tuple[int, str]:
    """Parse a note name at the start of `sym`; return (pitch class, rest)."""
    m = re.match(r"([A-Ga-g])([" + re.escape(flats + sharps) + r"]*)", sym)
    if not m:
        raise ChordParseError(f"no root in {sym!r}")
    pc = NOTE_PC[m.group(1).upper()] + _accidental_value(m.group(2), flats, sharps)
    return pc % 12, sym[m.end() :]


# --------------------------------------------------------------------------------------
# Harte

_HARTE_SHORTHANDS: dict[str, tuple[Interval, ...]] = {
    "maj": ((3, 0), (5, 0)),
    "min": ((3, -1), (5, 0)),
    "dim": ((3, -1), (5, -1)),
    "aug": ((3, 0), (5, 1)),
    "maj7": ((3, 0), (5, 0), (7, 0)),
    "min7": ((3, -1), (5, 0), (7, -1)),
    "7": ((3, 0), (5, 0), (7, -1)),
    "dim7": ((3, -1), (5, -1), (7, -2)),
    "hdim7": ((3, -1), (5, -1), (7, -1)),
    "hdim": ((3, -1), (5, -1), (7, -1)),
    "minmaj7": ((3, -1), (5, 0), (7, 0)),
    "maj6": ((3, 0), (5, 0), (6, 0)),
    "6": ((3, 0), (5, 0), (6, 0)),
    "min6": ((3, -1), (5, 0), (6, 0)),
    "9": ((3, 0), (5, 0), (7, -1), (9, 0)),
    "maj9": ((3, 0), (5, 0), (7, 0), (9, 0)),
    "min9": ((3, -1), (5, 0), (7, -1), (9, 0)),
    "11": ((3, 0), (5, 0), (7, -1), (9, 0), (11, 0)),
    "maj11": ((3, 0), (5, 0), (7, 0), (9, 0), (11, 0)),
    "min11": ((3, -1), (5, 0), (7, -1), (9, 0), (11, 0)),
    "13": ((3, 0), (5, 0), (7, -1), (9, 0), (13, 0)),
    "maj13": ((3, 0), (5, 0), (7, 0), (9, 0), (13, 0)),
    "min13": ((3, -1), (5, 0), (7, -1), (9, 0), (13, 0)),
    "sus2": ((2, 0), (5, 0)),
    "sus4": ((4, 0), (5, 0)),
    "5": ((5, 0),),
    "1": (),
}
_HARTE_IV = re.compile(r"^(\*?)([b#s]*)(\d+)$")


def _harte_interval(text: str) -> tuple[bool, Interval]:
    m = _HARTE_IV.match(text.strip())
    if not m:
        raise ChordParseError(f"bad Harte interval {text!r}")
    omit, acc, deg = m.group(1) == "*", m.group(2).replace("s", "#"), int(m.group(3))
    if deg not in DEGREE_SEMITONES and deg not in (8, 10, 12, 14):
        raise ChordParseError(f"bad Harte degree {deg}")
    deg = {8: 1, 10: 3, 12: 5, 14: 7}.get(deg, deg)
    return omit, (deg, _accidental_value(acc))


def _interval_pc(root: int, iv: Interval) -> int:
    return (root + DEGREE_SEMITONES[iv[0]] + iv[1]) % 12


def parse_harte(sym: str) -> ParsedChord | None:
    s = sym.strip()
    if s in ("N", "X", ""):
        return None
    root, rest = _root(s, flats="b", sharps="#")
    bass: int | None = None
    if "/" in rest:
        rest, bass_s = rest.rsplit("/", 1)
        if bass_s[:1] in "ABCDEFG":  # non-standard but common: a note name (C:maj/G)
            bass, extra = _root(bass_s, flats="b", sharps="#")
            if extra:
                raise ChordParseError(f"bad bass {bass_s!r}")
        else:
            _, biv = _harte_interval(bass_s)
            bass = _interval_pc(root, biv)
    shorthand, intervals = rest, ""
    if shorthand.startswith(":"):
        shorthand = shorthand[1:]
    if "(" in shorthand:
        if not shorthand.endswith(")"):
            raise ChordParseError(f"unbalanced parentheses in {sym!r}")
        shorthand, intervals = shorthand[:-1].split("(", 1)
    if shorthand == "" and not intervals:
        shorthand = "maj"
    if shorthand not in _HARTE_SHORTHANDS and shorthand != "":
        raise ChordParseError(f"unknown Harte shorthand {shorthand!r} in {sym!r}")
    names = set(_HARTE_SHORTHANDS.get(shorthand, ()))
    for item in filter(None, (x.strip() for x in intervals.split(","))):
        omit, iv = _harte_interval(item)
        if omit:
            names.discard(iv)
        elif iv != (1, 0):
            names.add(iv)
    if bass is not None and bass == root:
        bass = None
    return _make(root, names, bass)


# --------------------------------------------------------------------------------------
# Symbol dialects -> one suffix scanner

_SUFFIX_TOKENS = re.compile(
    r"""
    (?P<omit>omit|no(?=\d))
  | (?P<sixnine>6/9|69)
  | (?P<maj>maj|ma(?!dd)|Maj|MAJ|Δ|\^|j|M(?!aj))
  | (?P<min>min|mi|m|-)
  | (?P<hdim>hdim|ø|h|%)
  | (?P<dim>dim|o|°)
  | (?P<aug>aug|\+(?!\d))
  | (?P<sus>sus)
  | (?P<alt>alt)
  | (?P<add>add)
  | (?P<num>[b#+\-♭♯]?\d+)
  | (?P<sep>[\s(),.]+)
    """,
    re.VERBOSE,
)


def _scan(suffix: str, minus_is_minor: bool) -> list[tuple[str, str]]:
    toks: list[tuple[str, str]] = []
    i = 0
    while i < len(suffix):
        m = _SUFFIX_TOKENS.match(suffix, i)
        if not m or m.end() == i:
            raise ChordParseError(f"cannot read {suffix[i:]!r}")
        kind = m.lastgroup or ""
        text = m.group()
        # '-' before a digit after a chord number is a flat (C7-9); otherwise minor.
        after_number = toks and toks[-1][0] in ("num", "seventh")
        if kind == "min" and text == "-" and after_number and suffix[i + 1 : i + 2].isdigit():
            kind = "num_prefix"
        if kind == "min" and text == "-" and not minus_is_minor:
            kind = "num_prefix"
        if kind == "num_prefix":
            m2 = re.compile(r"-\d+").match(suffix, i)
            if not m2:
                raise ChordParseError(f"dangling '-' in {suffix!r}")
            toks.append(("num", "b" + m2.group()[1:]))
            i = m2.end()
            continue
        if kind != "sep":
            toks.append((kind, text))
        i = m.end()
    return toks


_KNOWN_NUMBERS = ("13", "11", "9", "7", "6", "5", "4", "2")


def _split_number(text: str) -> list[str] | None:
    """'7913' -> ['7', '9', '13'] (concatenated tensions, as some charts write them)."""
    if text == "":
        return []
    for n in _KNOWN_NUMBERS:
        if text.startswith(n):
            rest = _split_number(text[len(n) :])
            if rest is not None:
                return [n, *rest]
    return None


def _suffix_intervals(suffix: str, minus_is_minor: bool = True) -> set[Interval]:
    """Read a lead-sheet suffix ('maj9(#11)', '-7b5', '7sus4', 'm(add9)') into intervals."""
    toks: list[tuple[str, str]] = []
    for kind, text in _scan(suffix, minus_is_minor):
        digits = text.lstrip("b#+-♭♯")
        if kind == "num" and digits not in _KNOWN_NUMBERS and (parts := _split_number(digits)):
            prefix = text[: len(text) - len(digits)]
            toks += [("num", prefix + parts[0])] + [("num", x) for x in parts[1:]]
        else:
            toks.append((kind, text))
    third: int | None = 0  # 0 major, -1 minor, None none
    fifth: int | None = 0  # alteration of the 5th; None = no 5th
    seventh: int | None = None  # -1 b7, 0 maj7, -2 dim7
    extra: set[Interval] = set()
    maj_flag = False
    chord_number_seen = False
    i = 0

    def naturals_up_to(n: int) -> None:
        if n >= 9:
            extra.add((9, 0))
        if n == 11:
            extra.add((11, 0))
        if n == 13:
            extra.add((13, 0))

    while i < len(toks):
        kind, text = toks[i]
        nxt = toks[i + 1] if i + 1 < len(toks) else None
        if kind == "maj":
            maj_flag = True
            # Δ, ^, j alone mean maj7 (jazz); 'maj'/'M' alone mean a major triad,
            # unless a number follows.
            if text in ("Δ", "^", "j") and not (nxt and nxt[0] == "num" and nxt[1] in "791113"):
                seventh = 0
        elif kind == "min":
            third = -1
        elif kind == "hdim":
            third, fifth, seventh = -1, -1, -1
            if nxt and nxt[0] == "num" and nxt[1] == "7":
                i += 1
        elif kind == "dim":
            third, fifth = -1, -1
            if nxt and nxt[0] == "num" and nxt[1] == "7":
                seventh = -2
                i += 1
        elif kind == "aug":
            fifth = 1
        elif kind == "sixnine":
            extra.update({(6, 0), (9, 0)})
        elif kind == "sus":
            n = nxt[1] if nxt and nxt[0] == "num" and nxt[1] in ("2", "4", "9") else None
            if n == "2" or n == "9":
                third = None
                extra.add((2, 0))
                i += 1
            else:
                third = None
                extra.add((4, 0))
                if n == "4":
                    i += 1
        elif kind == "alt":
            seventh = -1 if seventh is None else seventh
            extra.update({(9, -1), (9, 1), (13, -1)})
        elif kind == "add":
            if not nxt or nxt[0] != "num":
                raise ChordParseError(f"'add' without a number in {suffix!r}")
            acc, deg = _num(nxt[1])
            deg = {2: 9, 4: 11}.get(deg, deg)
            extra.add((deg, acc))
            i += 1
        elif kind == "omit":
            if not nxt or nxt[0] != "num":
                raise ChordParseError(f"'no' without a number in {suffix!r}")
            _, deg = _num(nxt[1])
            if deg == 3:
                third = None
            elif deg == 5:
                fifth = None
            else:
                raise ChordParseError(f"cannot omit {deg}")
            i += 1
        elif kind == "num":
            acc, deg = _num(text)
            plain = text[0].isdigit()
            after_six = (6, 0) in extra and deg != 7
            if plain and not chord_number_seen and deg in (7, 9, 11, 13) and not after_six:
                chord_number_seen = True
                if seventh is None:
                    seventh = 0 if maj_flag else -1
                if third == -1 and fifth == -1 and seventh == -1 and deg > 7:
                    pass  # ø9 etc.
                naturals_up_to(deg)
            elif plain and deg == 6:
                extra.add((6, 0))
            elif plain and deg == 5 and not chord_number_seen and not extra and third == 0:
                third = None  # power chord
            elif plain and deg == 2 and not chord_number_seen:
                extra.add((9, 0))  # C2 = Cadd9 (keeps the third)
            elif plain and deg == 4 and not chord_number_seen:
                third = None
                extra.add((4, 0))
            elif deg == 5 and acc != 0:
                fifth = acc
            elif deg == 7 and acc < 0:
                seventh = -1 if acc == -1 else -2
            elif deg in (9, 11, 13) or (deg in (2, 4, 6) and acc != 0):
                deg = {2: 9, 4: 11, 6: 13}.get(deg, deg)
                extra.add((deg, acc))
                if plain and deg == 13:
                    extra.discard((6, 0))
            elif deg == 7 and plain and chord_number_seen:
                pass  # repeated 7, e.g. '7(7)'
            else:
                raise ChordParseError(f"unexpected number {text!r} in {suffix!r}")
        i += 1

    names: set[Interval] = set(extra)
    if third is not None:
        names.add((3, third))
    if fifth is not None:
        names.add((5, fifth))
    if seventh is not None:
        names.add((7, seventh))
    if fifth is not None and fifth != 0:
        names.discard((5, 0))
    return names


def _num(text: str) -> tuple[int, int]:
    acc = 0
    t = text
    while t and not t[0].isdigit():
        acc += -1 if t[0] in "b-♭" else 1
        t = t[1:]
    return acc, int(t)


def _split_bass(sym: str) -> tuple[str, str | None]:
    """Split 'C7/E' into ('C7', 'E'); keep '6/9' intact."""
    protected = sym.replace("6/9", "6~9")
    if "/" not in protected:
        return sym, None
    head, bass = protected.rsplit("/", 1)
    return head.replace("6~9", "6/9"), bass


def _symbol(
    sym: str,
    *,
    flats: str = "b♭",
    sharps: str = "#♯",
    bass_flats: str | None = None,
    bass_sharps: str | None = None,
    minus_is_minor: bool = True,
) -> ParsedChord:
    head, bass_s = _split_bass(sym.strip())
    root, suffix = _root(head, flats, sharps)
    bass = None
    if bass_s:
        bass, rest = _root(bass_s, bass_flats or flats, bass_sharps or sharps)
        if rest.strip():
            raise ChordParseError(f"bad bass {bass_s!r}")
        if bass == root:
            bass = None
    return _make(root, _suffix_intervals(suffix, minus_is_minor), bass)


_NO_CHORD = {"N", "NC", "N.C.", "N.C", "n", "X", "%", ""}


def _ireal(sym: str) -> ParsedChord | None:
    s = sym.strip().replace("*", "")
    if s in _NO_CHORD:
        return None
    s = s.replace("susadd3", "add11").replace("sus", "sus")
    # iReal 'h' = half-diminished, '^' = maj7, '-' = minor, 'o' = dim, '2' = add9.
    return _symbol(s)


def _weimar(sym: str) -> ParsedChord | None:
    s = sym.strip()
    if s in _NO_CHORD:
        return None
    head, bass = _split_bass(s)
    # Alterations are written after the number: 79b = 7 b9, 7911# = 7 9 #11, 713b = 7 b13.
    root_m = _ROOT.match(head)
    if not root_m:
        raise ChordParseError(f"no root in {sym!r}")
    root, suffix = head[: root_m.end()], head[root_m.end() :]
    suffix = suffix.replace("sus7", "7sus").replace("-j", "-^")
    m = re.match(r"^(-\^|-|j|o|\+|m7b5|sus)?(.*)$", suffix)
    assert m
    quality, nums = m.group(1) or "", m.group(2)
    aug = quality == "+" and nums != ""
    if aug:
        quality = ""
    if nums.startswith("j"):  # +j7 -> maj7 #5
        quality, nums = "^", nums[1:]
    tokens = re.findall(r"(alt|sus|#5|(?:13|11|9|7|6|5|4|2)[b#]?)", nums)
    if "".join(tokens) != nums:
        raise ChordParseError(f"cannot read Weimar suffix {suffix!r}")
    parts = []
    for t in tokens:
        mm = re.fullmatch(r"(\d+)([b#])", t)
        if mm and mm.group(1) not in ("6", "7"):
            parts.append(mm.group(2) + mm.group(1))
        elif mm:  # 7b / 6b would be odd; keep as written
            parts.append(t)
        else:
            parts.append(t)
    # The first number is the chord number; the rest are tensions in parentheses.
    rebuilt = quality + (parts[0] if parts else "")
    tensions = parts[1:] + (["#5"] if aug else [])
    if tensions:
        rebuilt += "(" + ",".join(tensions) + ")"
    return _symbol(root + rebuilt + (f"/{bass}" if bass else ""))


# Written-out pitches with octave numbers, at least two: 'E4,G4', 'G4,A4,C#5'.
_NOTE_LIST = re.compile(r"^[A-Ga-g][#\-b+]*\d(,[A-Ga-g][#\-b+]*\d)+$")


def _m21(sym: str) -> ParsedChord | None:
    s = sym.strip()
    if (
        s in _NO_CHORD
        or s.lower() in ("pedal", "n.c.", "chord symbol cannot be identified")
        or _NOTE_LIST.match(s)
    ):
        return None  # pedal markers and written-out dyads are not chord symbols
    head, bass = _split_bass(s)
    if bass and " " in bass.strip():  # music21 puts modifiers after the bass: 'D/F# add 2'
        bass, mods = bass.strip().split(" ", 1)
        head = head + " " + mods
    head = head.replace(" ", "")
    root_m = re.match(r"[A-G](-+|#+)?", head)
    if not root_m:
        raise ChordParseError(f"no root in {sym!r}")
    root = head[0] + root_m.group()[1:].replace("-", "b")
    suffix = head[root_m.end() :]
    if suffix in ("bpedal", "#pedal"):  # some files spell the flat 'b' here
        root, suffix = root + suffix[0], "pedal"
    if suffix == "pedal":
        suffix = "5"  # 'Bbpedal': a held bass note; the closest chord is a power chord
    suffix = suffix.replace("power", "5").replace("7+", "7#5").replace("addb9", "b9")
    suffix = suffix.replace("alter", "").replace("subtract", "omit")
    # music21/MusicXML degree 7 is the chord seventh of a dominant: 'sus add 7' = 7sus4.
    suffix = suffix.replace("add7", "addb7")
    suffix = re.sub(
        r"add([#b-]?)(\d+)", lambda m: f"add{m.group(1).replace('-', 'b')}{m.group(2)}", suffix
    )
    if bass:
        bass = bass[0] + bass[1:].replace("-", "b")
    return _symbol(root + suffix + (f"/{bass}" if bass else ""))


def _abc(sym: str) -> ParsedChord | None:
    s = sym.strip()
    if s in _NO_CHORD:
        return None
    if _NOTE_LIST.match(s):
        return None  # written-out dyads are not chord symbols
    head, bass = _split_bass(s)
    head = head[0].upper() + head[1:]
    if bass:
        bass = bass[0].upper() + bass[1:]
    # music21 ABC spells accidentals '-' (flat) and '#'/'+' (sharp); minor is 'm'.
    return _symbol(
        head + (f"/{bass}" if bass else ""),
        flats="-b",
        sharps="#+",
        minus_is_minor=False,
    )


def _chordonomicon(sym: str) -> ParsedChord | None:
    s = sym.strip()
    if s in _NO_CHORD:
        return None
    head, bass = _split_bass(s)
    m = re.match(r"([A-G])(s(?!us)|b)?", head)
    if not m:
        raise ChordParseError(f"no root in {sym!r}")
    root = m.group(1) + {"s": "#", "b": "b", None: ""}[m.group(2)]
    suffix = head[m.end() :].replace("no3d", "5")
    # 's' is a sharp: before a number (majs9 -> maj#9) or after one (911s -> 9#11).
    suffix = re.sub(r"(?<!u)s(?=\d)", "#", suffix)
    suffix = re.sub(
        r"(\d+?)(9|11|13)([sb])$",
        lambda m: m.group(1) + ("#" if m.group(3) == "s" else "b") + m.group(2),
        suffix,
    )
    suffix = re.sub(
        r"^(13|11|9|7)([sb])$",
        lambda m: m.group(1) + ("#" if m.group(2) == "s" else "b") + "9",
        suffix,
    )
    if bass == "":
        bass = None
    if bass:
        bm = re.fullmatch(r"([A-G])(s|b)?", bass)
        if not bm:
            raise ChordParseError(f"bad bass {bass!r}")
        bass = bm.group(1) + {"s": "#", "b": "b", None: ""}[bm.group(2)]
    root_pc, _ = _root(root)
    bass_pc = None if bass is None else _root(bass)[0]
    if bass_pc == root_pc:
        bass_pc = None
    if suffix in _HARTE_SHORTHANDS or suffix == "":
        names = set(_HARTE_SHORTHANDS[suffix or "maj"])
    else:
        names = _suffix_intervals(suffix)
    return _make(root_pc, names, bass_pc)


def _jazzcorpus(sym: str) -> ParsedChord | None:
    s = sym.strip()
    if s in _NO_CHORD:
        return None
    m = re.match(r"([A-G][b#]?)(.*)$", s)
    if not m:
        raise ChordParseError(f"no root in {sym!r}")
    root, rest = m.groups()
    # Jazz Corpus writes comma-separated components: 'b5,7' = 7(b5), 'm,M7' = m(maj7).
    rest = rest.replace("%7", "h7").replace("%", "h").replace("sus4,7", "7sus4")
    rest = re.sub(r"^(b5|5)?,?(m|aug)?,?(M7|m7|7)?$", _jc_parts, rest)
    return _symbol(root + rest)


def _jc_parts(m: re.Match[str]) -> str:
    five, qual, sev = m.group(1) or "", m.group(2) or "", m.group(3) or ""
    seventh = {"M7": "maj7", "m7": "m7", "7": "7", "": ""}[sev]
    if qual == "m" and sev == "M7":
        return "m(maj7)" + ("(b5)" if five == "b5" else "")
    if qual == "m" and seventh in ("7", "m7"):
        seventh = "7"
    out = (qual if qual else "") + seventh
    return out + ("(b5)" if five == "b5" else "")


_DIALECTS = {
    Dialect.HARTE: parse_harte,
    Dialect.IREAL: _ireal,
    Dialect.WEIMAR: _weimar,
    Dialect.M21: _m21,
    Dialect.ABC: _abc,
    Dialect.CHORDONOMICON: _chordonomicon,
    Dialect.JAZZCORPUS: _jazzcorpus,
}


def parse_chord(symbol: str, dialect: Dialect | str = Dialect.LEADSHEET) -> ParsedChord | None:
    """Parse one symbol. None means "no chord"; ChordParseError means unreadable."""
    d = Dialect(dialect)
    fn = _DIALECTS.get(d)
    if fn is not None:
        return fn(symbol)
    s = symbol.strip()
    if s in _NO_CHORD:
        return None
    return _symbol(s)


def describe(pc: ParsedChord | None) -> str:
    """Compact text used by the tests: 'G dom7 [b9,#9,b13] /B' (absolute names)."""
    if pc is None:
        return "N"
    names = ["C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"]
    out = f"{names[pc.root]} {pc.quality.value}"
    if pc.extensions:
        out += " [" + ",".join(e.value for e in pc.extensions) + "]"
    if pc.bass is not None:
        out += f" /{names[pc.bass]}"
    return out
