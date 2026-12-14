"""Composer: harmonic-rhythm planning and timed generation (tiny random model)."""

from __future__ import annotations

import json
from pathlib import Path

import numpy as np
import pytest
import torch
from hypothesis import given
from hypothesis import strategies as st

from ml.core.chord import Chord, Quality
from ml.core.controls import HarmonicRhythm
from ml.data.labels import harmonic_rhythm
from ml.model.controls import (
    BAR,
    LOOP_BARS,
    Composer,
    Request,
    bar_choices,
    pace_of,
    timing_plan,
)
from ml.model.sample import Generator
from ml.model.tokenizer import DURATIONS, Vocab
from ml.model.transformer import HarmonyTransformer, ModelConfig

GOLDEN = Path(__file__).resolve().parents[2] / "tests" / "golden"


@pytest.fixture(scope="module")
def composer() -> Composer:
    vocab = Vocab.from_json(json.loads((GOLDEN / "random.json").read_text())["vocab"])
    torch.manual_seed(4)
    cfg = ModelConfig(vocab_size=len(vocab), n_layers=1, d_model=32, n_heads=4, context=128)
    gen = Generator(HarmonyTransformer(cfg), vocab, torch.device("cpu"))
    return Composer(gen)


@given(st.lists(st.sampled_from(DURATIONS), min_size=1, max_size=16))
def test_pace_matches_the_training_labels(durs: list[int]) -> None:
    chords = [Chord(0, Quality.MAJ, duration=d) for d in durs]
    assert pace_of(len(durs), sum(durs)) == harmonic_rhythm(chords)


def test_plan_fixed_bars(composer: Composer) -> None:
    plan = timing_plan(Request(length=4, bars=2), composer.gen.reach_for, 4, 0)
    assert plan is not None
    assert plan.totals == {32}
    assert plan.hrhy == HarmonicRhythm.MEDIUM  # 8 sixteenths per chord on average


def test_plan_auto_bars_follow_pace(composer: Composer) -> None:
    for pace in (HarmonicRhythm.FAST, HarmonicRhythm.MEDIUM, HarmonicRhythm.SLOW):
        plan = timing_plan(Request(length=8, loop=True, pace=pace), composer.gen.reach_for, 8, 0)
        assert plan is not None
        assert plan.hrhy == pace
        for t in plan.totals:
            assert t % BAR == 0
            assert t // BAR in LOOP_BARS
            assert pace_of(8, t) == pace


def test_plan_floor_is_a_beat_when_it_fits(composer: Composer) -> None:
    plan = timing_plan(Request(length=8, bars=2), composer.gen.reach_for, 8, 0)
    assert plan is not None
    assert plan.min_duration == 4  # 8 chords in 2 bars: one per beat
    plan = timing_plan(Request(length=8, bars=1), composer.gen.reach_for, 8, 0)
    assert plan is not None
    assert plan.min_duration == 2  # asked for 8 in one bar: 8ths are the only way


@pytest.mark.parametrize("loop", [True, False])
def test_auto_bars_are_always_playable(composer: Composer, loop: bool) -> None:
    """Every auto choice is at most a chord per beat and fillable with real chord tokens,
    so timing is never silently dropped."""
    for n in range(1, 17):
        for pace in HarmonicRhythm:
            choices = bar_choices(n, None, pace, loop)
            assert choices
            for b in choices:
                assert b * BAR >= 4 * n or b == max(1, -(-n // 4))
                assert b * BAR in composer.gen.reach_for(1)[n]
            plan = timing_plan(
                Request(length=n, loop=loop, pace=pace), composer.gen.reach_for, n, 0
            )
            assert plan is not None


@pytest.mark.parametrize("seed", range(6))
def test_fast_lengths_are_not_crushed(composer: Composer, seed: int) -> None:
    req = Request(length=8, loop=True, pace=HarmonicRhythm.FAST, seed=seed)
    chords = composer.compose(req).best.candidate.chords
    assert all((c.duration or 0) >= 4 for c in chords)


def test_plan_off(composer: Composer) -> None:
    assert timing_plan(Request(timing=False), composer.gen.reach_for, 4, 0) is None


@pytest.mark.parametrize(("n", "bars"), [(4, 4), (4, 2), (6, 4), (3, 3)])
def test_compose_fills_the_bars(composer: Composer, n: int, bars: int) -> None:
    res = composer.compose(Request(length=n, bars=bars, seed=n + bars))
    chords = res.best.candidate.chords
    assert len(chords) == n
    assert sum(c.duration or 0 for c in chords) == bars * BAR
    for alt in res.alternatives:
        assert sum(c.duration or 0 for c in alt.candidate.chords) == bars * BAR


def test_compose_untimed(composer: Composer) -> None:
    chords = composer.compose(Request(length=4, timing=False, seed=1)).best.candidate.chords
    assert all(c.duration is None for c in chords)


def test_reroll_keeps_locked_lengths(composer: Composer) -> None:
    first = composer.compose(Request(length=5, bars=4, seed=9)).best.candidate.chords
    locked = [True, False, True, False, False]
    for seed in range(5):
        req = Request(length=5, bars=4, seed=100 + seed, chords=first, locked=locked)
        chords = composer.compose(req).best.candidate.chords
        assert chords[0] == first[0]  # harmony *and* length
        assert chords[2] == first[2]
        assert sum(c.duration or 0 for c in chords) == 4 * BAR


def test_reroll_untimed_progression_stays_untimed(composer: Composer) -> None:
    first = [Chord(0, Quality.MAJ), Chord(7, Quality.MAJ), Chord(9, Quality.MIN)]
    req = Request(length=3, bars=2, seed=3, chords=first, locked=[True, False, False])
    chords = composer.compose(req).best.candidate.chords
    assert all(c.duration is None for c in chords)


def _prog(degrees: list[int]) -> list[Chord]:
    return [Chord(d, Quality.MAJ) for d in degrees]


def test_cycle_period() -> None:
    from ml.data.labels import cycle_period

    assert cycle_period(_prog([0, 5, 7, 0, 5, 7])) == 3
    assert cycle_period(_prog([0, 5, 7, 0, 5, 7, 0])) == 3  # a partial last pass counts
    assert cycle_period(_prog([0, 5, 7, 0, 5])) == 5  # the cycle must fit twice
    assert cycle_period(_prog([0, 5, 0, 5, 0, 7])) == 6  # one change breaks it
    assert cycle_period(_prog([0, 5, 7])) == 3
    timed = [c.with_duration(d) for c, d in zip(_prog([0, 7, 0, 7]), [4, 8, 16, 4], strict=True)]
    assert cycle_period(timed) == 2  # lengths are ignored


def test_repeats_follow_the_calibrated_rate(composer: Composer) -> None:
    from ml.model.sample import Candidate

    cycle = Candidate(_prog([0, 5, 7, 9] * 4), [0.0] * 16)
    plain = Candidate(_prog([0, 5, 7, 9, 2, 4, 5, 7, 0, 9, 2, 7, 4, 5, 2, 7]), [0.0] * 16)
    pool = [cycle, plain]
    saved = composer.repeat_rate
    try:
        composer.repeat_rate = [0.0] * 16 + [0.3]
        picks = [
            composer._match_repeats(pool, Request(length=16), np.random.default_rng(s))
            for s in range(2000)
        ]
        assert all(len(p) == 1 for p in picks)
        share = sum(p[0] is cycle for p in picks) / len(picks)
        assert 0.26 < share < 0.34
        # No candidate agrees with the draw: the whole pool stays.
        composer.repeat_rate = [0.0] * 16 + [1.0]
        assert composer._match_repeats([plain], Request(length=16), np.random.default_rng(1)) == [
            plain
        ]
        # Locked re-rolls are left alone.
        req = Request(length=16, chords=plain.chords, locked=[True] + [False] * 15)
        assert composer._match_repeats(pool, req, np.random.default_rng(1)) == pool
        # No calibration for this length: unchanged.
        composer.repeat_rate = []
        assert composer._match_repeats(pool, Request(length=16), np.random.default_rng(1)) == pool
    finally:
        composer.repeat_rate = saved
