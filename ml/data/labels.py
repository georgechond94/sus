"""Auto-labels for training windows (spec step 7, "Auto-labels")."""

from __future__ import annotations

from collections.abc import Sequence

import numpy as np

from ml.core.chord import SEVENTH_QUALITIES, Chord, Extension, Quality
from ml.core.controls import HarmonicRhythm
from ml.core.key import MODE_SCALES, Mode

ALTERED = frozenset({Extension.B9, Extension.S9, Extension.S11, Extension.B13})
DIM_AUG = frozenset({Quality.DIM, Quality.DIM7, Quality.M7B5, Quality.AUG})
SIXTHS = frozenset({Quality.MAJ6, Quality.MIN6})


def chord_complexity(c: Chord, mode: Mode) -> float:
    """Spec weights: 7th +1, each extension +1 (altered +1.5), non-diatonic root +1.5,
    slash/inversion +0.5, dim/aug +1. A 6th chord counts like a 7th (one added tone)."""
    score = 0.0
    if c.quality in SEVENTH_QUALITIES or c.quality in SIXTHS:
        score += 1.0
    for e in c.extensions:
        score += 1.5 if e in ALTERED else 1.0
    if c.degree not in MODE_SCALES[mode]:
        score += 1.5
    if c.bass is not None:
        score += 0.5
    if c.quality in DIM_AUG:
        score += 1.0
    return score


def window_complexity(chords: Sequence[Chord], mode: Mode) -> float:
    return sum(chord_complexity(c, mode) for c in chords) / max(len(chords), 1)


def harmonic_rhythm(chords: Sequence[Chord]) -> HarmonicRhythm:
    """fast: chords change more often than every half bar (4/4); slow: every 1.5 bars or less
    often; unknown without timing."""
    durs = [c.duration for c in chords if c.duration is not None]
    if not durs or len(durs) < len(chords):
        return HarmonicRhythm.UNKNOWN
    mean = sum(durs) / len(durs)
    if mean < 8:
        return HarmonicRhythm.FAST
    if mean < 24:
        return HarmonicRhythm.MEDIUM
    return HarmonicRhythm.SLOW


# Last -> first root movements that close a loop: V-I, IV-I, bVII-I, or the same chord.
LOOP_INTERVALS = frozenset({5, 7, 2})


def loops(chords: Sequence[Chord]) -> bool:
    if len(chords) < 2:
        return False
    first, last = chords[0], chords[-1]
    if last.harmony_equals(first):
        return True
    return (first.degree - last.degree) % 12 in LOOP_INTERVALS


def cycle_period(chords: Sequence[Chord]) -> int:
    """Length of the shortest cycle the progression repeats exactly (harmony only, lengths
    ignored), or len(chords) when it is not a repeat: C F G C F G -> 3. The cycle must fit
    at least twice; a partial final pass counts (C F G C F G C -> 3, C F G C F -> 5)."""
    n = len(chords)
    for p in range(1, n // 2 + 1):
        if all(chords[i].harmony_equals(chords[i - p]) for i in range(p, n)):
            return p
    return n


def complexity_edges(
    scores: Sequence[float], weights: Sequence[float] | None = None
) -> list[float]:
    """Four cut points for five (optionally weighted) quantile buckets; a score equal to an
    edge falls below it. The pipeline weights each window by 1 / (windows from its source
    family) so the buckets span the musical range instead of Chordonomicon's pop (ADR 0005).

    Ties are common (a third of windows are plain diatonic triads scoring 0), so each edge is
    the distinct value whose cumulative share is closest to its target quantile, while leaving
    enough distinct values for the buckets above it. With at least five distinct values every
    bucket is non-empty and the edges strictly increase.
    """
    if not scores:
        return [0.0, 0.0, 0.0, 0.0]
    values, inverse = np.unique(np.asarray(scores, dtype=np.float64), return_inverse=True)
    w = np.ones(len(scores)) if weights is None else np.asarray(weights, dtype=np.float64)
    mass = np.bincount(inverse, weights=w)
    cum = np.cumsum(mass) / mass.sum()
    edges: list[float] = []
    lo = 0  # smallest allowed index into `values`
    for i, q in enumerate((0.2, 0.4, 0.6, 0.8)):
        hi = len(values) - 1 - (4 - i)  # leave one distinct value per bucket above
        if hi < lo:
            edges.append(edges[-1] if edges else float(values[0]))
            continue
        idx = lo + int(np.argmin(np.abs(cum[lo : hi + 1] - q)))
        edges.append(float(values[idx]))
        lo = idx + 1
    return edges


def complexity_bucket(score: float, edges: Sequence[float]) -> int:
    """1..5; a score equal to an edge falls in the lower bucket."""
    b = 1
    for e in edges:
        if score > e:
            b += 1
    return b
