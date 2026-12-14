from __future__ import annotations

import pytest

from ml.data.parse_chord import ChordParseError, describe
from ml.data.parse_roman import parse_roman

CASES = [
    # Rock Corpus: major-scale degrees, d7 = dominant, h7 = half-dim, x7 = dim7, s4 = sus4.
    ("rock", "C:V7", "G dom7"), ("rock", "C:IV7", "F maj7"), ("rock", "C:IVd7", "F dom7"),
    ("rock", "A:bVII", "G maj"), ("rock", "A:i", "A min"), ("rock", "C:V11", "G dom7sus4 [9]"),
    ("rock", "C:V7/V", "D dom7"), ("rock", "C:iih7", "D m7b5"), ("rock", "C:viix7/V", "F# dim7"),
    ("rock", "C:I64", "C maj /G"), ("rock", "C:Vs4", "G sus4"), ("rock", "E:bIII", "G maj"),
    ("rock", "N", "N"),
    # When in Rome (music21): minor vi/vii raised, VI/VII natural; '-' = flat; N6 = bII6.
    ("m21", "C minor:VII", "Bb maj"), ("m21", "C minor:viio7", "B dim7"),
    ("m21", "C minor:VI", "Ab maj"), ("m21", "C minor:III", "Eb maj"),
    ("m21", "C minor:V65", "G dom7 /B"), ("m21", "C major:ii65", "D min7 /F"),
    ("m21", "C major:V42", "G dom7 /F"), ("m21", "C major:I6/4", "C maj /G"),
    ("m21", "C minor:Ger65", "Ab dom7"), ("m21", "C major:V7/IV", "C dom7"),
    ("m21", "C major:V6/5/V", "D dom7 /F#"), ("m21", "C major:Cad64", "C maj /G"),
    ("m21", "C major:iiø65", "D m7b5 /F"), ("m21", "D minor:N6", "Eb maj /G"),
    ("m21", "F major:IV/V[I]", "F maj"), ("m21", "G minor:VImaj7", "Eb maj7"),
    ("m21", "G major:-VI", "Eb maj"), ("m21", "Bb major:V7/V/V", "G dom7"),
    # DCML (Mozart): natural minor, explicit raised degrees, suspensions in parentheses.
    ("dcml", "C:I", "C maj"), ("dcml", "Cmin:#viio7", "B dim7"), ("dcml", "Cmin:VI", "Ab maj"),
    ("dcml", "Cmin:vii", "Bb min"), ("dcml", "C:V(64)", "G maj"),
    ("dcml", "C:vii%7/V", "F# m7b5"), ("dcml", "C:nan", "N"),
]  # fmt: skip


@pytest.mark.parametrize(("dialect", "label", "expected"), CASES)
def test_roman(dialect: str, label: str, expected: str) -> None:
    assert describe(parse_roman(label, dialect)) == expected


@pytest.mark.parametrize("label", ["C:Q7", "C:V7/Z", "nokey", "H:I"])
def test_bad_labels_raise(label: str) -> None:
    with pytest.raises(ChordParseError):
        parse_roman(label, "m21")
