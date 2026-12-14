"""Parse Roman-numeral chord labels (Rock Corpus, When in Rome / music21, DCML) into chords.

Labels look like 'F:V7', 'Bb major:ii65', 'Cmin:#viio7/V'. The local key before ':' is
resolved, the numeral is placed in it (the conventions differ per dialect, see below), figured
bass gives the inversion, and '/x' tonicises a secondary key. The result is a `ParsedChord`
with absolute pitch classes, like `parse_chord`.

Degree conventions in minor keys:
- ROCK (de Clercq & Temperley): always relative to the *major* scale; bIII, bVI, bVII.
- M21 (RomanText, music21 defaults): natural minor, except lowercase vi/vii, which are raised
  (vii° is the leading-tone chord); VI and VII are the natural degrees.
- DCML: natural minor; raised degrees are written explicitly (#vii°).
"""

from __future__ import annotations

import re
from enum import StrEnum

from ml.data.parse_chord import NOTE_PC, ChordParseError, Interval, ParsedChord, _make

MAJOR = (0, 2, 4, 5, 7, 9, 11)
NAT_MINOR = (0, 2, 3, 5, 7, 8, 10)
NUMERALS = ("I", "II", "III", "IV", "V", "VI", "VII")


class RomanDialect(StrEnum):
    ROCK = "rock"
    M21 = "m21"
    DCML = "dcml"


_NUMERAL = re.compile(
    r"^(?P<acc>[b#]*)(?P<num>VII|VI|IV|V|III|II|I|vii|vi|iv|v|iii|ii|i)"
    r"(?P<qual>o|ø|%|h|x|\+|d|M)?(?P<rest>.*)$"
)
_AUG6 = {  # augmented sixths as the closest chord on bVI (root position, b6 in the bass)
    "Ger": ((3, 0), (5, 0), (7, -1)),  # Ger6 = Ab C Eb F# ~ Ab7
    "It": ((3, 0), (7, -1)),  # It6 = Ab C F# ~ Ab7 (no 5th)
    "Fr": ((3, 0), (5, -1), (7, -1)),  # Fr6 = Ab C D F# ~ Ab7(b5)
}


def _key(text: str) -> tuple[int, bool]:
    """'Bb major' / 'Bb minor' / 'Bb' / 'bbmin' / 'f#' -> (tonic, is_minor)."""
    t = text.strip()
    minor = False
    for suffix in (" minor", " major", "min", "maj", ":minor", ":major"):
        if t.endswith(suffix):
            minor = "min" in suffix
            t = t[: -len(suffix)].strip()
            break
    m = re.fullmatch(r"([A-Ga-g])([b#-]*)", t)
    if not m:
        raise ChordParseError(f"bad key {text!r}")
    if m.group(1).islower() and not text.strip().endswith(("major", "maj")):
        minor = True  # DCML/RomanText: lowercase key = minor
    pc = NOTE_PC[m.group(1).upper()] + sum(-1 if c in "b-" else 1 for c in m.group(2))
    return pc % 12, minor


def _degree(acc: str, num: str, minor: bool, dialect: RomanDialect) -> int:
    idx = NUMERALS.index(num.upper())
    shift = sum(-1 if c == "b" else 1 for c in acc)
    if not minor or dialect is RomanDialect.ROCK:
        return (MAJOR[idx] + shift) % 12
    base = NAT_MINOR[idx]
    if dialect is RomanDialect.M21 and idx in (5, 6):
        # vi/vii are raised, VI/VII natural; accidentals are cautionary, never doubled.
        raised = num.islower()
        if shift > 0:
            raised = True
        elif shift < 0:
            raised = False
        return (base + (1 if raised else 0)) % 12
    return (base + shift) % 12


def _scale(minor: bool) -> tuple[int, ...]:
    return NAT_MINOR if minor else MAJOR


def _diatonic_seventh(root_deg: int, minor: bool, is_dominant_function: bool) -> int:
    """Seventh (semitones above the root) taken from the key; V7 is always dominant."""
    if is_dominant_function:
        return 10
    scale = _scale(minor)
    for interval in (10, 11):
        if (root_deg + interval) % 12 in scale:
            return interval
    return 10


_FIGURES = {
    "": (0, False),
    "7": (0, True),
    "6": (1, False),
    "64": (2, False),
    "6/4": (2, False),
    "65": (1, True),
    "6/5": (1, True),
    "43": (2, True),
    "4/3": (2, True),
    "42": (3, True),
    "4/2": (3, True),
    "2": (3, True),
    "9": (0, True),
    "11": (0, True),
    "13": (0, True),
}  # fmt: skip  (inversion, has seventh)


def _parse_in_key(label: str, tonic: int, minor: bool, dialect: RomanDialect) -> ParsedChord:
    label = re.sub(r"\[[^\]]*\]", "", label)
    if "/" in label:
        # Secondary chords: 'V7/V', 'viio7/ii', chained 'V/V/V'. Splitting only before a
        # numeral keeps figures like 6/4 intact.
        parts = re.split(r"/(?=[b#]*[IViv])", label)
        if len(parts) > 1:
            head, *targets = parts
            t_tonic, t_minor = tonic, minor
            for target in reversed(targets):
                m = _NUMERAL.match(target)
                if not m or m.group("rest"):
                    raise ChordParseError(f"bad secondary target {target!r}")
                deg = _degree(m.group("acc"), m.group("num"), t_minor, dialect)
                t_tonic = (t_tonic + deg) % 12
                t_minor = m.group("num").islower() or m.group("qual") in ("o", "ø", "%", "h")
            return _parse_in_key(head, t_tonic, t_minor, dialect)

    label = re.sub(r"\([^)]*\)", "", label)  # DCML suspensions/added notes: V(64), I(94)
    label = re.sub(r"\[[^\]]*\]", "", label)  # RomanText additions/omissions: I[add6]
    label = label.replace("maj7", "M7").replace("54", "")
    if label.startswith("-"):
        label = "b" + label[1:]  # music21 writes flats as '-'
    if label.startswith("N6") or label == "N":
        label = "bII6" if label.startswith("N6") else label  # Neapolitan sixth
    if label.startswith("Cad64"):
        label = "I64"
    for name, ivs in _AUG6.items():
        if label.startswith(name):
            root = (tonic + 8) % 12
            return _make(root, set(ivs), None)

    m = _NUMERAL.match(label)
    if not m:
        raise ChordParseError(f"bad Roman numeral {label!r}")
    acc, num, qual, rest = m.group("acc"), m.group("num"), m.group("qual") or "", m.group("rest")
    sus4 = rest.startswith("s4")
    rest = rest.removeprefix("s4")
    b5 = rest.endswith("b5")
    rest = rest.removesuffix("b5")
    if qual == "d":  # Rock Corpus: explicit dominant seventh, figure follows ('d7', 'd42')
        qual = "dom"
    if rest not in _FIGURES:
        raise ChordParseError(f"bad figure {rest!r} in {label!r}")
    inversion, has7 = _FIGURES[rest]
    deg = _degree(acc, num, minor, dialect)
    root = (tonic + deg) % 12
    upper = num.isupper()

    third = 4 if upper else 3
    fifth = 7
    if qual in ("o", "x", "ø", "%", "h"):
        third, fifth = 3, 6
    elif qual == "+":
        third, fifth = 4, 8
    if b5:
        fifth = 6
    seventh: int | None = None
    if has7 or qual == "dom":
        if qual in ("o", "x"):
            seventh = 9
        elif qual in ("ø", "%", "h") or qual == "dom":
            seventh = 10
        elif qual == "M":
            seventh = 11
        elif upper:
            dominant = num.upper() == "V" and not acc
            seventh = _diatonic_seventh(deg, minor, dominant)
            if upper and rest in ("9", "11", "13") and seventh == 11 and num.upper() == "V":
                seventh = 10
        else:
            seventh = 10
    names: set[Interval] = {(1, 0)}
    names.add((3, 0) if third == 4 else (3, -1))
    if fifth == 7:
        names.add((5, 0))
    elif fifth == 6:
        names.add((5, -1))
    else:
        names.add((5, 1))
    if seventh is not None:
        names.add({9: (7, -2), 10: (7, -1), 11: (7, 0)}[seventh])
    if rest == "9":
        names.add((9, 0))
    elif rest == "11":  # pop 'V11' is a 9sus4 (IV/V)
        names.discard((3, 0))
        names.discard((3, -1))
        names.update({(9, 0), (4, 0)})
    elif rest == "13":
        names.add((13, 0))
    if sus4:
        names.discard((3, 0))
        names.discard((3, -1))
        names.add((4, 0))
    bass_interval = (0, third, fifth, seventh if seventh is not None else 0)[inversion]
    bass = None if inversion == 0 else (root + bass_interval) % 12
    return _make(root, names, bass)


def parse_roman(label: str, dialect: RomanDialect | str) -> ParsedChord | None:
    """Parse 'LocalKey:numeral'. None for no-chord labels ('N', 'nan')."""
    d = RomanDialect(dialect)
    if label.strip() in ("N", "X", "nan", ""):
        return None
    if ":" not in label:
        raise ChordParseError(f"no local key in {label!r}")
    key_text, numeral = label.rsplit(":", 1)
    numeral = numeral.strip()
    if numeral in ("N", "nan", "", "X"):
        return None
    tonic, minor = _key(key_text)
    return _parse_in_key(numeral, tonic, minor, d)
