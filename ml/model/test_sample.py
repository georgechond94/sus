"""Sampler: grammar, chord counts and the whole-bar duration constraint (tiny random model)."""

from __future__ import annotations

import json
from pathlib import Path

import pytest
import torch

from ml.core.chord import Chord, Quality
from ml.core.controls import Controls, HarmonicRhythm
from ml.core.key import Mode
from ml.model.sample import Generator, SampleParams
from ml.model.tokenizer import DURATIONS, Vocab
from ml.model.transformer import HarmonyTransformer, ModelConfig

GOLDEN = Path(__file__).resolve().parents[2] / "tests" / "golden"


@pytest.fixture(scope="module")
def gen() -> Generator:
    vocab = Vocab.from_json(json.loads((GOLDEN / "random.json").read_text())["vocab"])
    torch.manual_seed(3)
    cfg = ModelConfig(vocab_size=len(vocab), n_layers=1, d_model=32, n_heads=4, context=128)
    return Generator(HarmonyTransformer(cfg), vocab, torch.device("cpu"))


def controls(n: int) -> Controls:
    return Controls(mode=Mode.MAJOR, length=n, harmonic_rhythm=HarmonicRhythm.MEDIUM, loop=True)


@pytest.mark.parametrize(("n", "bars"), [(1, 1), (3, 2), (4, 4), (5, 4), (7, 8), (16, 8)])
def test_durations_fill_whole_bars(gen: Generator, n: int, bars: int) -> None:
    p = SampleParams(num=16, with_durations=True, duration_totals=frozenset({16 * bars}))
    cands = gen.generate(controls(n), n, seed=n * 31 + bars, params=p)
    assert len(cands) == 16
    for c in cands:
        assert len(c.chords) == n
        assert all(ch.duration in DURATIONS for ch in c.chords)
        assert sum(ch.duration or 0 for ch in c.chords) == 16 * bars


def test_any_of_several_totals(gen: Generator) -> None:
    totals = frozenset({32, 64})
    p = SampleParams(num=32, with_durations=True, duration_totals=totals)
    sums = {sum(ch.duration or 0 for ch in c.chords) for c in gen.generate(controls(4), 4, 5, p)}
    assert sums <= totals


def test_impossible_total_is_rejected(gen: Generator) -> None:
    p = SampleParams(num=4, with_durations=True, duration_totals=frozenset({5 * 32 + 1}))
    with pytest.raises(ValueError, match="no way to fill"):
        gen.generate(controls(2), 2, 0, p)


def test_harmony_logprob_excludes_durations(gen: Generator) -> None:
    """Same seed, same harmony tokens: the per-chord log-probabilities must not change
    meaning when durations are generated (surprise is calibrated on harmony only)."""
    p = SampleParams(num=8, with_durations=True, duration_totals=frozenset({64}))
    for c in gen.generate(controls(4), 4, 11, p):
        assert all(lp < 0 for lp in c.chord_logprobs)
        assert len(c.chord_logprobs) == 4


def test_infill_counts_locked_durations(gen: Generator) -> None:
    chords = [
        Chord(0, Quality.MAJ, duration=16),
        Chord(7, Quality.MAJ, duration=8),
        Chord(9, Quality.MIN, duration=8),
        Chord(5, Quality.MAJ, duration=32),
    ]
    locked = [True, False, False, True]
    # 4 bars in all; the locked chords take 48 sixteenths, so the two new ones share 16.
    p = SampleParams(num=16, with_durations=True, duration_totals=frozenset({64 - 48}))
    for c in gen.infill(controls(4), chords, locked, 7, p):
        assert c.chords[0] == chords[0]
        assert c.chords[3] == chords[3]
        assert sum(ch.duration or 0 for ch in c.chords) == 64
