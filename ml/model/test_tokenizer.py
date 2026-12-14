from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import pytest
from hypothesis import given
from hypothesis import strategies as st

from ml.core.chord import EXTENSIONS, QUALITIES, Chord
from ml.core.controls import Controls, HarmonicRhythm, Style
from ml.core.golden import VOCAB_COMBOS, render
from ml.core.key import Mode
from ml.model.tokenizer import (
    DURATIONS,
    TokenizeError,
    Tokenizer,
    Vocab,
    fixed_tokens,
    quantize_duration,
)

GOLDEN = Path(__file__).resolve().parents[2] / "tests" / "golden"
_T: dict[str, Any] = json.loads((GOLDEN / "tokens.json").read_text(encoding="utf-8"))
VOCAB = Vocab(c.split("+") for c in _T["extension_combos"])
TOK = Tokenizer(VOCAB)


def _controls(obj: dict[str, Any]) -> Controls:
    return Controls(
        style=Style(obj["style"]) if obj["style"] else None,
        complexity=obj["complexity"],
        mode=Mode(obj["mode"]) if obj["mode"] else None,
        length=obj["length"],
        harmonic_rhythm=HarmonicRhythm(obj["harmonic_rhythm"]) if obj["harmonic_rhythm"] else None,
        loop=obj["loop"],
    )


def test_fixed_ids() -> None:
    assert len(fixed_tokens()) == _T["num_fixed_tokens"]
    for token, token_id in _T["fixed_ids"].items():
        assert VOCAB.id(token) == token_id, token


def test_ext_tokens_are_appended_in_canonical_order() -> None:
    assert list(VOCAB.tokens[_T["num_fixed_tokens"] :]) == _T["expected_ext_order"]


@pytest.mark.parametrize(("d", "bucket"), _T["durations"])
def test_quantize_duration(d: int, bucket: int) -> None:
    assert quantize_duration(d) == bucket


@pytest.mark.parametrize("case", _T["chords"])
def test_chord_tokens(case: dict[str, Any]) -> None:
    chord = Chord.from_json(case["chord"])
    tokens = TOK.chord_tokens(chord, with_duration=case["with_duration"])
    assert tokens == case["tokens"]


@pytest.mark.parametrize("case", _T["sequences"])
def test_sequences_roundtrip(case: dict[str, Any]) -> None:
    controls = _controls(case["controls"])
    chords = [Chord.from_json(c) for c in case["chords"]]
    tokens = TOK.sequence_tokens(controls, chords, with_durations=case["with_durations"])
    assert tokens == case["tokens"]
    decoded = TOK.decode(TOK.encode(controls, chords, case["with_durations"]))
    assert decoded.controls == controls
    expected = [c if case["with_durations"] else c.with_duration(None) for c in chords]
    assert list(decoded.chords) == expected


@pytest.mark.parametrize("case", _T["decode_ok"])
def test_decode_ok(case: dict[str, Any]) -> None:
    d = TOK.decode_tokens(case["tokens"])
    assert d.controls == _controls(case["controls"])
    assert [c.to_json() for c in d.chords] == case["chords"]


@pytest.mark.parametrize("case", _T["decode_error"], ids=lambda c: c["note"])
def test_decode_error(case: dict[str, Any]) -> None:
    with pytest.raises(TokenizeError):
        TOK.decode_tokens(case["tokens"])


def test_vocab_json_roundtrip_and_hash_check() -> None:
    obj = VOCAB.to_json()
    again = Vocab.from_json(obj)
    assert again.tokens == VOCAB.tokens
    assert again.hash == VOCAB.hash
    tampered = dict(obj, tokens=[*obj["tokens"][:-1], "EXT_9+13"])
    with pytest.raises(TokenizeError):
        Vocab.from_json(tampered)


def test_vocab_size_is_in_spec_range_for_a_realistic_corpus() -> None:
    v = Vocab(c.split("+") for c in VOCAB_COMBOS)
    assert 124 < len(v) <= 300


def test_random_golden_is_up_to_date() -> None:
    assert (GOLDEN / "random.json").read_text(encoding="utf-8") == render(), (
        "tests/golden/random.json is stale: run `make golden`"
    )


# Property: decode(encode(x)) == x for every chord whose extensions are in the vocab.

in_vocab_exts = st.sampled_from([(), *VOCAB.extension_combos])


@given(
    chords=st.lists(
        st.builds(
            Chord,
            degree=st.integers(0, 11),
            quality=st.sampled_from(QUALITIES),
            extensions=in_vocab_exts,
            bass=st.one_of(st.none(), st.integers(0, 11)),
            duration=st.sampled_from(DURATIONS),
        ),
        max_size=16,
    ),
)
def test_roundtrip_property(chords: list[Chord]) -> None:
    # Canonicalisation may turn an in-vocab combo into a different one; skip those.
    chords = [c for c in chords if not c.extensions or c.extensions in VOCAB.extension_combos]
    decoded = TOK.decode(TOK.encode(Controls(), chords, with_durations=True))
    assert list(decoded.chords) == chords


@given(st.integers(1, 10_000))
def test_quantize_returns_a_bucket_and_is_monotonic(d: int) -> None:
    assert quantize_duration(d) in DURATIONS
    assert quantize_duration(d) <= quantize_duration(d + 1)


def test_rare_combo_maps_to_ext_rare() -> None:
    every = Chord(7, QUALITIES[6], tuple(EXTENSIONS[:3]))  # dom7 b9 9 #9
    assert TOK.chord_tokens(every)[2] == "EXT_rare"
