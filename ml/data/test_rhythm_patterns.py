"""Harmonic-rhythm pattern table: what is kept, and how it is sampled."""

from __future__ import annotations

from pathlib import Path

import pyarrow as pa
import pyarrow.parquet as pq

from ml.data.rhythm_patterns import MIN_STYLE, RhythmPatterns, build


def chords(durs: list[int]) -> str:
    return ";".join(f"0,maj,,,{d}" for d in durs)


def write(tmp: Path, rows: list[tuple[bool, str, str]]) -> Path:
    path = tmp / "w.parquet"
    timing, style, ch = zip(*rows, strict=True)
    pq.write_table(
        pa.table({"timing": list(timing), "style": list(style), "chords": list(ch)}), path
    )
    return path


def test_keeps_notated_whole_bar_patterns_only(tmp_path: Path) -> None:
    rows = [
        (True, "pop", chords([16, 16, 16, 16])),  # kept
        (True, "pop", chords([14, 18, 14, 18])),  # pushes: 8th-early changes, dropped
        (True, "pop", chords([16, 16, 16, 8])),  # 3.5 bars, dropped
        (True, "pop", chords([20, 12, 16, 16])),  # 20 is not a chord-length token, dropped
        (False, "pop", "0,maj,,,;7,maj,,,"),  # untimed, dropped
        (True, "pop", chords([8, 8, 16, 32])),  # kept
    ]
    out = tmp_path / "r.json"
    build(write(tmp_path, rows), out)
    r = RhythmPatterns.load(out)
    assert r is not None
    assert sorted(p for p, _ in r.patterns["4|4"]) == [(8, 8, 16, 32), (16, 16, 16, 16)]
    assert "pop|4|4" not in r.patterns  # too few windows for a style entry


def test_style_entries_and_fallback(tmp_path: Path) -> None:
    rows = [(True, "jazz", chords([8, 8, 8, 8, 16, 16]))] * MIN_STYLE
    rows += [(True, "pop", chords([16, 16, 16, 16, 8, 8]))] * 3
    out = tmp_path / "r.json"
    build(write(tmp_path, rows), out)
    r = RhythmPatterns.load(out)
    assert r is not None
    for seed in range(20):
        assert r.sample(6, [4], seed, "jazz") == [8, 8, 8, 8, 16, 16]
        assert sum(r.sample(6, [4], seed, "pop") or []) == 64  # falls back to all styles
    assert r.sample(6, [2], 0) is None  # nothing fills 2 bars with 6 chords here


def test_sampling_follows_frequency(tmp_path: Path) -> None:
    rows = [(True, "pop", chords([16, 16, 16, 16]))] * 90
    rows += [(True, "pop", chords([16, 8, 8, 32]))] * 10
    out = tmp_path / "r.json"
    build(write(tmp_path, rows), out)
    r = RhythmPatterns.load(out)
    assert r is not None
    even = sum(r.sample(4, [4], s) == [16, 16, 16, 16] for s in range(1000))
    assert 850 <= even <= 950
