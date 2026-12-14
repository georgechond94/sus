from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import pytest
from hypothesis import given
from hypothesis import strategies as st

from ml.core.chord import EXTENSIONS, QUALITIES, Chord, ChordError, Extension, Quality
from ml.core.format import chord_symbol, roman_numeral
from ml.core.key import Key, Mode

GOLDEN = Path(__file__).resolve().parents[2] / "tests" / "golden"
_CHORDS: dict[str, Any] = json.loads((GOLDEN / "chords.json").read_text(encoding="utf-8"))


def _id(case: dict[str, Any]) -> str:
    return case.get("note") or f"{case['symbol']} in {case['key']}"


@pytest.mark.parametrize("case", _CHORDS["cases"], ids=_id)
def test_golden_canonical(case: dict[str, Any]) -> None:
    assert Chord.from_json(case["input"]).to_json() == case["canonical"]


@pytest.mark.parametrize("case", _CHORDS["cases"], ids=_id)
def test_golden_symbol_and_roman(case: dict[str, Any]) -> None:
    chord = Chord.from_json(case["input"])
    key = Key.from_json(case["key"])
    assert (chord_symbol(chord, key), roman_numeral(chord, key)) == (
        case["symbol"],
        case["roman"],
    )


@pytest.mark.parametrize("case", _CHORDS["invalid"], ids=lambda c: c["note"])
def test_golden_invalid(case: dict[str, Any]) -> None:
    with pytest.raises(ChordError):
        Chord.from_json(case["input"])


def test_bool_is_not_a_degree() -> None:
    with pytest.raises(ChordError):
        Chord(True, Quality.MAJ)


def test_duration_does_not_affect_harmony_equality() -> None:
    a = Chord(2, Quality.MIN7, duration=8)
    assert a.harmony_equals(a.with_duration(16))
    assert a != a.with_duration(16)


# Property tests: canonicalisation is idempotent and symbols never crash.

chords = st.builds(
    Chord,
    degree=st.integers(0, 11),
    quality=st.sampled_from(QUALITIES),
    extensions=st.sets(st.sampled_from(EXTENSIONS)).map(tuple),
    bass=st.one_of(st.none(), st.integers(0, 11)),
    duration=st.one_of(st.none(), st.integers(1, 64)),
)
keys = st.builds(Key, tonic=st.integers(0, 11), mode=st.sampled_from(list(Mode)))


@given(chords)
def test_canonical_is_idempotent(c: Chord) -> None:
    again = Chord.from_json(c.to_json())
    assert again == c
    assert again.to_json() == c.to_json()


@given(chords)
def test_canonical_invariants(c: Chord) -> None:
    exts = set(c.extensions)
    assert c.bass != c.degree
    assert list(c.extensions) == sorted(c.extensions, key=list(Extension).index)
    if c.quality is Quality.POWER:
        assert not exts
    if c.quality in {Quality.DOM7, Quality.MAJ7, Quality.MIN7}:
        assert not exts & {Extension.ADD9, Extension.ADD11}
        if Extension.N11 in exts or Extension.N13 in exts:
            assert Extension.N9 not in exts


@given(chords, keys)
def test_symbols_are_well_formed(c: Chord, k: Key) -> None:
    sym = chord_symbol(c, k)
    rn = roman_numeral(c, k)
    assert sym[0] in "ABCDEFG"
    assert "♭♭" not in sym
    assert "♯♯" not in sym
    assert (c.bass is not None) == ("/" in sym.replace("6/9", ""))
    assert rn.lstrip("♭♯")[0] in "IViv"
