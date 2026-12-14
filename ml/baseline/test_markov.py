from __future__ import annotations

import random

import numpy as np
import pytest

from ml.baseline.markov import BOS, SPECIAL, KNTable, MarkovModel, generate, reroll, state_of
from ml.core.chord import Chord, Quality

Q = Quality
PROGS = [
    [Chord(0, Q.MAJ), Chord(9, Q.MIN), Chord(5, Q.MAJ), Chord(7, Q.DOM7)],
    [Chord(2, Q.MIN7), Chord(7, Q.DOM7), Chord(0, Q.MAJ7)],
    [Chord(0, Q.MAJ), Chord(5, Q.MAJ), Chord(7, Q.MAJ), Chord(0, Q.MAJ)],
    [Chord(9, Q.MIN), Chord(5, Q.MAJ), Chord(0, Q.MAJ), Chord(7, Q.MAJ)],
]


def _model() -> MarkovModel:
    rng = random.Random(0)
    seqs = [rng.choice(PROGS) for _ in range(3000)]
    states = list(SPECIAL) + sorted({state_of(c) for p in PROGS for c in p})
    index = {s: i for i, s in enumerate(states)}
    enc = [[index[state_of(c)] for c in s] for s in seqs]
    jazz = [e for e, s in zip(enc, seqs, strict=True) if s is PROGS[1]]
    return MarkovModel(
        states, index, KNTable().fit(enc), {("jazz", 4, "major"): KNTable().fit(jazz)}
    )


MODEL = _model()


@pytest.mark.parametrize("history", [[], [3], [3, 4], [99 % len(MODEL.states), 5]])
@pytest.mark.parametrize("cell", [(None, None, None), ("jazz", 4, "major")])
def test_distributions_sum_to_one_and_scalar_matches(history: list[int], cell: tuple) -> None:  # type: ignore[type-arg]
    p = MODEL.dist(history, *cell)
    assert p.sum() == pytest.approx(1.0)
    assert p[BOS] == 0.0
    for w in range(2, MODEL.vocab):
        assert MODEL.prob(w, history, *cell) == pytest.approx(p[w], rel=0.02, abs=1e-4)


def test_learns_the_ii_v_i() -> None:
    dm7, g7, cmaj7 = (MODEL.index[state_of(c)] for c in PROGS[1])
    assert int(np.argmax(MODEL.dist([dm7, g7], "jazz", 4, "major"))) == cmaj7


def test_generation_is_seeded_and_respects_length() -> None:
    a = generate(MODEL, 6, seed=7)
    assert a == generate(MODEL, 6, seed=7)
    assert len(a) == 6
    assert all(
        not (x.harmony_equals(y) and y.harmony_equals(z))
        for x, y, z in zip(a, a[1:], a[2:], strict=False)
    )


def test_loop_rejection_sampling_closes_the_loop() -> None:
    for seed in range(5):
        prog = generate(MODEL, 4, seed=seed, loop=True)
        first, last = MODEL.index[state_of(prog[0])], MODEL.index[state_of(prog[-1])]
        assert MODEL.dist([last])[first] >= 0.05


def test_reroll_keeps_locked_chords() -> None:
    prog = PROGS[0]
    locked = [True, False, False, True]
    out = reroll(MODEL, prog, locked, seed=3, sweeps=10)
    assert out[0] == prog[0]
    assert out[3] == prog[3]
    assert len(out) == 4
    assert np.isfinite(MODEL.logprob(out, None, None)[0])
