"""Display formatting: chord symbols (D7/F♯) and Roman numerals (V7/V).

Display only: the model never sees these strings. Mirrored in engine-cpp/core/format.hpp and
pinned by tests/golden/chords.json. Conventions are in docs/decisions/0002-canonical-chord.md.
"""

from __future__ import annotations

from ml.core.chord import Chord, Extension, Quality
from ml.core.key import MODE_PARENT_STEP, Key

LETTERS = "CDEFGAB"
LETTER_PC = (0, 2, 4, 5, 7, 9, 11)
MAJOR_SCALE = (0, 2, 4, 5, 7, 9, 11)
NUMERALS = ("I", "II", "III", "IV", "V", "VI", "VII")
FLAT, SHARP = "♭", "♯"

# Spelling of each parent-major tonic: (letter index, accidental).
_PARENT_MAJOR: dict[int, tuple[int, int]] = {
    0: (0, 0), 1: (1, -1), 2: (1, 0), 3: (2, -1), 4: (2, 0), 5: (3, 0),
    6: (4, -1), 7: (4, 0), 8: (5, -1), 9: (5, 0), 10: (6, -1), 11: (6, 0),
}  # fmt: skip
_FLAT_KEYS = frozenset({1, 3, 5, 6, 8, 10})
_FLAT_NAMES = ("C", "D♭", "D", "E♭", "E", "F", "G♭", "G", "A♭", "A", "B♭", "B")
_SHARP_NAMES = ("C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B")

# Degree -> (step above the tonic, alteration), relative to the tonic's major scale.
_ROMAN_FLAT: dict[int, tuple[int, int]] = {
    0: (0, 0), 1: (1, -1), 2: (1, 0), 3: (2, -1), 4: (2, 0), 5: (3, 0),
    6: (4, -1), 7: (4, 0), 8: (5, -1), 9: (5, 0), 10: (6, -1), 11: (6, 0),
}  # fmt: skip
# Diminished-family chords on chromatic degrees are spelled as raised degrees (♯i°7, ♯ivø7).
_ROMAN_SHARP: dict[int, tuple[int, int]] = {
    **_ROMAN_FLAT, 1: (0, 1), 3: (1, 1), 6: (3, 1), 8: (4, 1), 10: (5, 1),
}  # fmt: skip
_DIM_FAMILY = frozenset({Quality.DIM, Quality.DIM7, Quality.M7B5})
_MINOR_CASE = frozenset(
    {Quality.MIN, Quality.DIM, Quality.MIN7, Quality.M7B5, Quality.DIM7, Quality.MINMAJ7,
     Quality.MIN6}
)  # fmt: skip
_RARE_LETTER_NAMES = frozenset({(0, -1), (3, -1), (2, 1), (6, 1)})  # C♭ F♭ E♯ B♯

_SYMBOL_BASE: dict[Quality, str] = {
    Quality.MAJ: "", Quality.MIN: "m", Quality.DIM: "dim", Quality.AUG: "aug",
    Quality.SUS2: "sus2", Quality.SUS4: "sus4", Quality.DOM7: "7", Quality.DOM7SUS4: "7sus4",
    Quality.MAJ7: "maj7", Quality.MIN7: "m7", Quality.M7B5: "m7♭5", Quality.DIM7: "dim7",
    Quality.MINMAJ7: "m(maj7)", Quality.MAJ6: "6", Quality.MIN6: "m6", Quality.POWER: "5",
}  # fmt: skip
_ROMAN_BASE: dict[Quality, str] = {
    Quality.MAJ: "", Quality.MIN: "", Quality.DIM: "°", Quality.AUG: "+",
    Quality.SUS2: "sus2", Quality.SUS4: "sus4", Quality.DOM7: "7", Quality.DOM7SUS4: "7sus4",
    Quality.MAJ7: "maj7", Quality.MIN7: "7", Quality.M7B5: "ø7", Quality.DIM7: "°7",
    Quality.MINMAJ7: "(maj7)", Quality.MAJ6: "6", Quality.MIN6: "6", Quality.POWER: "5",
}  # fmt: skip
# On these, the highest natural tension replaces the 7 (C9, Dm11, G13, Bm9♭5).
_REPLACES_SEVEN = frozenset(
    {Quality.DOM7, Quality.MAJ7, Quality.MIN7, Quality.MINMAJ7, Quality.M7B5, Quality.DOM7SUS4}
)
_NATURALS = (Extension.N9, Extension.N11, Extension.N13)
_ADDS = (Extension.ADD9, Extension.ADD11)
_ALT = (Extension.B9, Extension.S9, Extension.B13)


def _accidental(n: int) -> str:
    return FLAT * -n if n < 0 else SHARP * n


def _spell(letter: int, pc: int) -> tuple[int, int]:
    """Accidental needed for `letter` to sound as `pc`, in -6..5."""
    return letter, (pc - LETTER_PC[letter] + 6) % 12 - 6


class _KeySpelling:
    def __init__(self, key: Key) -> None:
        step = MODE_PARENT_STEP[key.mode]
        parent = (key.tonic - MAJOR_SCALE[step]) % 12
        parent_letter, _ = _PARENT_MAJOR[parent]
        self.tonic = key.tonic
        self.tonic_letter = (parent_letter + step) % 7
        self.diatonic = frozenset(
            _spell((parent_letter + i) % 7, (parent + MAJOR_SCALE[i]) % 12) for i in range(7)
        )
        self.fallback = _FLAT_NAMES if parent in _FLAT_KEYS else _SHARP_NAMES

    def name(self, letter: int, acc: int) -> str:
        return LETTERS[letter] + _accidental(acc)

    def respell(self, pc: int) -> tuple[int, int]:
        name = self.fallback[pc]
        letter = LETTERS.index(name[0])
        return _spell(letter, pc)


def _roman_step(chord: Chord) -> tuple[int, int]:
    table = _ROMAN_SHARP if chord.quality in _DIM_FAMILY else _ROMAN_FLAT
    return table[chord.degree]


def _bass_step(chord: Chord, interval: int) -> int:
    if interval == 6:
        return 4 if chord.quality in _DIM_FAMILY else 3
    if interval == 8:
        return 4 if chord.quality is Quality.AUG else 5
    return (0, 1, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6)[interval]


def _ext_text(e: Extension) -> str:
    v = e.value
    if v[0] == "b":
        return FLAT + v[1:]
    if v[0] == "#":
        return SHARP + v[1:]
    return v


def chord_suffix(quality: Quality, extensions: tuple[Extension, ...], roman: bool) -> str:
    """Quality + extensions as text, e.g. 'maj9(♯11)'; `roman` selects the numeral style."""
    base = (_ROMAN_BASE if roman else _SYMBOL_BASE)[quality]
    if quality is Quality.DOM7 and set(extensions) == set(_ALT):
        return base + "alt"
    naturals = [e for e in extensions if e in _NATURALS]
    items = [e for e in extensions if e not in _NATURALS]
    if quality in _REPLACES_SEVEN and naturals:
        base = base.replace("7", naturals.pop().value, 1)
    items = sorted(naturals + items, key=list(Extension).index)
    if quality in (Quality.MAJ6, Quality.MIN6) and Extension.ADD9 in items:
        base += "/9"
        items.remove(Extension.ADD9)
    if quality is Quality.MAJ and items and all(e in _ADDS for e in items):
        return base + "".join(e.value for e in items)
    if items:
        base += "(" + ",".join(_ext_text(e) for e in items) + ")"
    return base


def chord_symbol(chord: Chord, key: Key) -> str:
    """Absolute chord symbol spelled for the key, e.g. 'D7/F♯' for (2, dom7, bass 6) in C."""
    sp = _KeySpelling(key)
    step, _ = _roman_step(chord)
    pc = (key.tonic + chord.degree) % 12
    letter, acc = _spell((sp.tonic_letter + step) % 7, pc)
    if abs(acc) >= 2 or ((letter, acc) in _RARE_LETTER_NAMES and (letter, acc) not in sp.diatonic):
        letter, acc = sp.respell(pc)
    out = sp.name(letter, acc) + chord_suffix(chord.quality, chord.extensions, roman=False)
    if chord.bass is not None:
        interval = (chord.bass - chord.degree) % 12
        bass_pc = (key.tonic + chord.bass) % 12
        b_letter, b_acc = _spell((letter + _bass_step(chord, interval)) % 7, bass_pc)
        if abs(b_acc) >= 2:
            b_letter, b_acc = sp.respell(bass_pc)
        out += "/" + sp.name(b_letter, b_acc)
    return out


def _numeral(step: int, alt: int, lower: bool) -> str:
    n = NUMERALS[step]
    return _accidental(alt) + (n.lower() if lower else n)


def roman_numeral(chord: Chord, key: Key) -> str:
    """Roman numeral relative to the tonic's major scale, e.g. 'V7/V', '♭VImaj7', 'iiø7'.

    Display only. The slash bass is not shown; the chord symbol carries it.
    """
    suffix = chord_suffix(chord.quality, chord.extensions, roman=True)
    scale = set(key.scale)
    d = chord.degree
    if chord.quality is Quality.DOM7:
        tones = {d, (d + 4) % 12, (d + 7) % 12, (d + 10) % 12}
        target = (d + 5) % 12
        if not tones <= scale and target != 0 and target in scale and (target + 7) % 12 in scale:
            t_step, t_alt = _ROMAN_FLAT[target]
            lower = (target + 4) % 12 not in scale
            return "V" + suffix + "/" + _numeral(t_step, t_alt, lower)
    step, alt = _roman_step(chord)
    return _numeral(step, alt, chord.quality in _MINOR_CASE) + suffix
