from __future__ import annotations

from pathlib import Path

import pytest
from hypothesis import given
from hypothesis import strategies as st

from ml.data.parse_chord import ChordParseError, Dialect, classify, describe, parse_chord

CASES = [
    line.rstrip("\n").split("\t")
    for line in (Path(__file__).parent / "testdata" / "parse_chord_cases.tsv")
    .read_text(encoding="utf-8")
    .splitlines()
    if line and not line.startswith("#")
]


def test_fixture_covers_every_dialect_with_enough_cases() -> None:
    assert len(CASES) + len(EDGE_CASES) >= 300
    assert {c[0] for c in CASES} >= {d.value for d in Dialect} - {"leadsheet"}


@pytest.mark.parametrize(("dialect", "corpus", "symbol", "expected"), CASES)
def test_real_corpus_symbols(dialect: str, corpus: str, symbol: str, expected: str) -> None:
    assert describe(parse_chord(symbol, dialect)) == expected, corpus


EDGE_CASES = [
    # Generic lead sheet spellings named in the spec.
    ("leadsheet", "C:maj7", None),  # not lead sheet notation
    ("leadsheet", "Cmaj7", "C maj7"),
    ("leadsheet", "CΔ7", "C maj7"),
    ("leadsheet", "CΔ", "C maj7"),
    ("leadsheet", "CM7", "C maj7"),
    ("leadsheet", "C^7", "C maj7"),
    ("leadsheet", "C-7", "C min7"),
    ("leadsheet", "Cm7", "C min7"),
    ("leadsheet", "Cø", "C m7b5"),
    ("leadsheet", "Cø7", "C m7b5"),
    ("leadsheet", "C7alt", "C dom7 [b9,#9,b13]"),
    ("leadsheet", "C/E", "C maj /E"),
    ("leadsheet", "Cm(maj7)", "C minmaj7"),
    ("leadsheet", "C7(b9,#11)", "C dom7 [b9,#11]"),
    ("leadsheet", "C7-9", "C dom7 [b9]"),
    ("leadsheet", "C7+5", "C dom7 [b13]"),
    ("leadsheet", "Cmaj9#11", "C maj7 [9,#11]"),
    ("leadsheet", "C6/9", "C maj6 [add9]"),
    ("leadsheet", "Cm6/9", "C min6 [add9]"),
    ("leadsheet", "Cm(add9)", "C min [add9]"),
    ("leadsheet", "Csus2", "C sus2"),
    ("leadsheet", "C7sus4", "C dom7sus4"),
    ("leadsheet", "C9sus4", "C dom7sus4 [9]"),
    ("leadsheet", "Cdim7", "C dim7"),
    ("leadsheet", "C°7", "C dim7"),
    ("leadsheet", "Caug", "C aug"),
    ("leadsheet", "C7no3", "C dom7"),
    ("leadsheet", "F#m7b5/C", "F# m7b5 /C"),
    ("leadsheet", "Bbmaj7", "Bb maj7"),
    ("leadsheet", "N.C.", "N"),
    # Harte syntax.
    ("harte", "C:(3,5,b7)", "C dom7"),
    ("harte", "C:(b3,b5,bb7)", "C dim7"),
    ("harte", "C:min7/b7", "C min7 /Bb"),
    ("harte", "C:maj(*3)", "C power"),
    ("harte", "C:sus4(b7,9)", "C dom7sus4 [9]"),
    ("harte", "C:maj/G", "C maj /G"),  # Band-in-a-Box note-name bass
]


@pytest.mark.parametrize(("dialect", "symbol", "expected"), EDGE_CASES)
def test_edge_cases(dialect: str, symbol: str, expected: str | None) -> None:
    if expected is None:
        with pytest.raises(ChordParseError):
            parse_chord(symbol, dialect)
    else:
        assert describe(parse_chord(symbol, dialect)) == expected


@pytest.mark.parametrize(
    ("dialect", "symbol"),
    [("ireal", "H7"), ("harte", "C:foo"), ("harte", "C:(3,5"), ("leadsheet", "Cxyz"),
     ("weimar", "C7q"), ("ireal", "C7add")],
)  # fmt: skip
def test_unreadable_symbols_raise(dialect: str, symbol: str) -> None:
    with pytest.raises(ChordParseError):
        parse_chord(symbol, dialect)


def test_classify_rules() -> None:
    assert classify({(3, 0), (5, 0), (7, -1), (5, 1)})[0].value == "dom7"
    assert classify({(3, -1), (5, -1), (6, 0)})[0].value == "dim7"
    assert classify({(5, 0)})[0].value == "power"


ROOTS = ["C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"]
SUFFIXES = ["", "m", "7", "maj7", "m7", "m7b5", "dim7", "7alt", "9sus4", "13#11", "6/9", "m(maj7)"]


@given(st.integers(0, 11), st.integers(0, 11), st.sampled_from(SUFFIXES))
def test_transposition_invariance(r1: int, r2: int, suffix: str) -> None:
    a = parse_chord(ROOTS[r1] + suffix)
    b = parse_chord(ROOTS[r2] + suffix)
    assert a is not None
    assert b is not None
    assert (a.quality, a.extensions) == (b.quality, b.extensions)
    assert a.transposed(r2 - r1) == b


@given(st.sampled_from([c for c in CASES if c[3] != "N"]))
def test_parsed_chords_are_canonical(case: list[str]) -> None:
    pc = parse_chord(case[2], case[0])
    assert pc is not None
    chord = pc.to_chord(tonic=0)
    assert chord.extensions == pc.extensions
    assert chord.bass != chord.degree
