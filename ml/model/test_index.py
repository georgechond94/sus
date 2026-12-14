"""Corpus index: songs per 6-chord run, and the lookup the M4 report uses."""

from __future__ import annotations

import numpy as np

from ml.core.chord import Chord, Quality
from ml.model.index import rarest_copy, runs, song_counts


def _prog(degrees: list[int]) -> list[Chord]:
    return [Chord(d, Quality.MAJ) for d in degrees]


def test_song_counts_are_distinct_songs_and_sorted_unsigned() -> None:
    big = np.uint64(0xF000_0000_0000_0001)  # above 2**63: negative as int64
    small = np.uint64(5)
    hashes = np.array([big, small, big, big, small], dtype=np.uint64)
    songs = np.array([1, 1, 1, 2, 3], dtype=np.int64)  # big: songs 1, 1, 2; small: 1, 3
    h, n = song_counts(hashes, songs)
    assert h.tolist() == [int(small), int(big)]  # unsigned order, not int64 order
    assert n.tolist() == [2, 2]


def test_rarest_copy_finds_runs_above_2_63() -> None:
    a = _prog([0, 5, 7, 9, 2, 4])
    b = _prog([0, 7, 9, 5, 0, 7])
    ha, hb = runs(a)[0], runs(b)[0]
    hashes, songs = song_counts(
        np.array([ha, hb, hb, hb], dtype=np.uint64), np.array([1, 1, 2, 3], dtype=np.int64)
    )
    assert rarest_copy(a, hashes, songs) == 1
    assert rarest_copy(b, hashes, songs) == 3
    assert rarest_copy([*b, Chord(2, Quality.MIN)], hashes, songs) == 3  # first run copied
    assert rarest_copy(_prog([0, 2, 4, 5, 7, 9]), hashes, songs) == 0
    assert rarest_copy(_prog([0, 5, 7]), hashes, songs) == 0  # shorter than a run
    # Both runs present: the rarer one counts.
    assert rarest_copy([*a, *b], hashes, songs) == 1


def test_lookup_across_the_whole_hash_range() -> None:
    rng = np.random.default_rng(0)
    progs = [_prog([int(x) for x in rng.integers(0, 12, 6)]) for _ in range(400)]
    hs = np.array([runs(p)[0] for p in progs], dtype=np.uint64)
    assert (hs >= np.uint64(2**63)).any()
    assert (hs < np.uint64(2**63)).any()
    hashes, songs = song_counts(hs, np.arange(len(hs), dtype=np.int64))
    assert all(rarest_copy(p, hashes, songs) >= 1 for p in progs)
