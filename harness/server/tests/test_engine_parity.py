"""The C++ engine (through pybind11) agrees with the Python core and keeps its invariants."""

from __future__ import annotations

import random
import zlib

import pytest

from harness.server.engine import ENGINE
from ml.core.chord import EXTENSIONS, QUALITIES, Chord
from ml.core.format import chord_symbol, roman_numeral
from ml.core.key import Key, Mode
from ml.core.tones import pitch_classes

pytestmark = pytest.mark.skipif(ENGINE is None, reason="run `make py-engine` first")


def _random_chord(rng: random.Random) -> Chord:
    exts = tuple(e for e in EXTENSIONS if rng.random() < 0.2)
    bass = rng.randrange(12) if rng.random() < 0.25 else None
    return Chord(rng.randrange(12), rng.choice(QUALITIES), exts, bass)


def test_display_parity_with_python() -> None:
    assert ENGINE is not None
    rng = random.Random(3)
    for _ in range(500):
        c = _random_chord(rng)
        key = Key(rng.randrange(12), rng.choice(list(Mode)))
        assert ENGINE.chord_symbol(c.to_json(), key.tonic, key.mode.value) == chord_symbol(c, key)
        assert ENGINE.roman_numeral(c.to_json(), key.tonic, key.mode.value) == roman_numeral(c, key)


@pytest.mark.parametrize("style", ["auto", "drop2", "rootless_a", "shell", "upper_structure"])
def test_voicings_use_chord_tones_and_keep_the_bass(style: str) -> None:
    assert ENGINE is not None
    rng = random.Random(zlib.crc32(style.encode()))  # stable across runs (hash() is salted)
    for _ in range(100):
        chords = [_random_chord(rng) for _ in range(rng.randint(2, 8))]
        tonic = rng.randrange(12)
        out = ENGINE.voice([c.to_json() for c in chords], tonic, {"style": style, "complexity": 4})
        assert len(out) == len(chords)
        for c, v in zip(chords, out, strict=True):
            notes = v["notes"]
            assert notes == sorted(notes)
            assert v["bass"] < notes[0]
            expected_bass = (tonic + (c.bass if c.bass is not None else c.degree)) % 12
            assert v["bass"] % 12 == expected_bass
            # Every voiced pitch is a chord tone, an extension, or a stock colour (9, 13)
            # that the rootless/quartal/upper-structure styles may add.
            colours = {(tonic + c.degree + x) % 12 for x in (2, 9, 5)}
            allowed = set(pitch_classes(c, tonic)) | colours
            assert {n % 12 for n in notes} <= allowed, (c.to_json(), notes)
