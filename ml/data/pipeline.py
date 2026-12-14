"""`make data`: raw corpora -> one clean, key-relative, labelled dataset in Parquet.

    uv run python -m ml.data.pipeline [--raw data/raw] [--out data/processed] [--limit N]

Steps (docs/DESIGN.md "Data pipeline"): ingest (adapters) -> parse (strict, per-source failure
counts; songs with >5% unparseable chords dropped) -> key (annotated, else detected with
confidence >= 0.6) -> normalise to the key -> collapse + segment into 2-16 chord windows ->
de-duplicate (<= 3 copies of any sequence, cleanest sources first) -> auto-label -> split by
song group (90/5/5) -> Parquet + a stats JSON for the data report.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import time
from array import array
from collections import Counter
from collections.abc import Iterator
from dataclasses import dataclass, field
from fractions import Fraction
from pathlib import Path
from typing import Any

import pyarrow as pa
import pyarrow.parquet as pq

from ml.core.chord import Chord
from ml.core.codec import encode_chords, harmony_key
from ml.core.key import Mode
from ml.data import labels, segment
from ml.data.keys import KeyModel, detect_key, load_key_model
from ml.data.records import ParseStats, RawSong
from ml.data.sources import choco, chordonomicon, hooktheory, ireal

MAX_UNPARSEABLE = 0.05
MIN_KEY_CONFIDENCE = 0.6
MAX_COPIES = 3
UNTRUSTED_KEYS = {"choco/jazz-corpus"}  # annotated keys disagree with the music; detect instead

SCHEMA = pa.schema(
    [
        ("window_id", pa.string()),
        ("source", pa.string()),
        ("song_id", pa.string()),
        ("group_key", pa.string()),
        ("split", pa.string()),
        ("style", pa.string()),
        ("mode", pa.string()),
        ("tonic", pa.int8()),
        ("key_detected", pa.bool_()),
        ("key_confidence", pa.float32()),
        ("length", pa.int8()),
        ("complexity", pa.float32()),
        ("hrhy", pa.string()),
        ("loop", pa.bool_()),
        ("timing", pa.bool_()),
        ("meter", pa.string()),
        ("weight", pa.float32()),
        ("chords", pa.string()),
    ]
)


@dataclass
class Stats:
    songs_in: Counter[str] = field(default_factory=Counter)
    songs_kept: Counter[str] = field(default_factory=Counter)
    dropped_unparseable: Counter[str] = field(default_factory=Counter)
    dropped_key: Counter[str] = field(default_factory=Counter)
    dropped_short: Counter[str] = field(default_factory=Counter)
    windows: Counter[str] = field(default_factory=Counter)
    duplicates: Counter[str] = field(default_factory=Counter)
    key_confidence: list[float] = field(default_factory=list)
    detected_modes: Counter[str] = field(default_factory=Counter)


def group_key(song: RawSong) -> str:
    """Songs with the same normalised title share a split across all sources."""
    if song.title:
        t = song.title.lower()
        t = re.sub(r"\(.*?\)|\[.*?\]", "", t)
        t = re.sub(r"^(the|a|an)\s+", "", t.strip())
        t = re.sub(r"[^a-z0-9]+", "", t)
        if len(t) >= 3:
            return "t:" + t
    return f"s:{song.source}:{song.song_id}"


def source_family(source: str) -> str:
    """'choco/billboard' -> 'choco', 'ireal-forum' -> 'ireal'."""
    return source.split("/")[0].split("-")[0]


def split_of(gkey: str) -> str:
    b = int(hashlib.sha1(gkey.encode()).hexdigest()[:8], 16) % 100
    return "train" if b < 90 else ("valid" if b < 95 else "test")


def _dur16(d: Fraction | None, timing: bool) -> int | None:
    if not timing or d is None:
        return None
    return max(1, round(d))


def song_windows(
    song: RawSong, model: KeyModel, stats: Stats
) -> Iterator[tuple[list[Chord], int, Mode, bool, float]]:
    """(window, tonic, mode, detected, confidence) for every window of one song."""
    n = len(song.events)
    bad = sum(1 for e in song.events if e.symbol.startswith("?"))
    if n == 0 or bad / n > MAX_UNPARSEABLE:
        stats.dropped_unparseable[song.source] += 1
        return
    annotated = song.source not in UNTRUSTED_KEYS and (
        song.key is not None or any(e.key for e in song.events)
    )
    detected, conf = False, 1.0
    if annotated:
        keys = [e.key or song.key for e in song.events]
    else:
        pairs = [
            (e.chord, float(e.duration) if e.duration else 1.0) for e in song.events if e.chord
        ]
        if len(pairs) < 3:
            stats.dropped_short[song.source] += 1
            return
        chords_, durs = zip(*pairs, strict=True)
        guess = detect_key(chords_, durs, model)
        stats.key_confidence.append(guess.confidence)
        if guess.confidence < MIN_KEY_CONFIDENCE:
            stats.dropped_key[song.source] += 1
            return
        stats.detected_modes[guess.mode.value] += 1
        detected, conf = True, guess.confidence
        keys = [(guess.tonic, guess.mode)] * n
    # Normalise to the local key; N.C. and key changes start new sections.
    chords: list[Chord] = []
    starts: list[bool] = []
    regions: list[tuple[int, Mode]] = []
    prev_key = None
    new_section = True
    bar_len = song.meter[0] * 16 // max(song.meter[1], 1)
    for e, k in zip(song.events, keys, strict=True):
        if e.chord is None or k is None:
            new_section = True
            continue
        if k != prev_key or e.section is not None:
            new_section = True
        chords.append(e.chord.to_chord(k[0], _dur16(e.duration, song.timing)))
        starts.append(new_section)
        regions.append(k)
        prev_key, new_section = k, False
    if not chords:
        stats.dropped_short[song.source] += 1
        return
    stats.songs_kept[song.source] += 1
    # Collapse within each key region so a region's key stays attached to its windows.
    i = 0
    while i < len(chords):
        j = i + 1
        while j < len(chords) and regions[j] == regions[i]:
            j += 1
        c, s = segment.collapse(chords[i:j], starts[i:j])
        tonic, mode = regions[i]
        for w in segment.windows(c, s, bar_len, song.timing):
            yield w, tonic, mode, detected, conf
        i = j


def all_songs(raw: Path, parse_stats: ParseStats, limit: int | None) -> Iterator[RawSong]:
    """Cleanest sources first, so de-duplication keeps their copies."""
    yield from hooktheory.iter_songs(raw, parse_stats)
    yield from choco.iter_songs(raw, parse_stats)
    yield from ireal.iter_songs(raw, parse_stats)
    yield from chordonomicon.iter_songs(raw, parse_stats, limit=limit)


def run(raw: Path, out: Path, limit: int | None = None) -> dict[str, Any]:
    t0 = time.time()
    out.mkdir(parents=True, exist_ok=True)
    model = load_key_model()
    parse_stats, stats = ParseStats(), Stats()
    copies: Counter[str] = Counter()
    rows: dict[str, list[Any]] = {f.name: [] for f in SCHEMA}
    complexities = array("f")
    families: list[str] = []
    tmp = out / "windows.unbucketed.parquet"
    writer = pq.ParquetWriter(tmp, SCHEMA, compression="zstd")

    def flush() -> None:
        if rows["window_id"]:
            writer.write_table(pa.Table.from_pydict(rows, schema=SCHEMA))
            for k in rows:
                rows[k] = []

    for song in all_songs(raw, parse_stats, limit):
        stats.songs_in[song.source] += 1
        gkey = group_key(song)
        split = split_of(gkey)
        for idx, (w, tonic, mode, detected, conf) in enumerate(song_windows(song, model, stats)):
            hk = harmony_key(w)
            if copies[hk] >= MAX_COPIES:
                stats.duplicates[song.source] += 1
                continue
            copies[hk] += 1
            stats.windows[song.source] += 1
            row = {
                "window_id": f"{song.source}:{song.song_id}:{idx}",
                "source": song.source,
                "song_id": song.song_id,
                "group_key": gkey,
                "split": split,
                "style": song.style.value if song.style else "unknown",
                "mode": mode.value,
                "tonic": tonic,
                "key_detected": detected,
                "key_confidence": conf,
                "length": len(w),
                "complexity": labels.window_complexity(w, mode),
                "hrhy": labels.harmonic_rhythm(w).value,
                "loop": labels.loops(w),
                "timing": song.timing,
                "meter": f"{song.meter[0]}/{song.meter[1]}",
                "weight": song.weight,
                "chords": encode_chords(w),
            }
            for k, v in row.items():
                rows[k].append(v)
            complexities.append(float(row["complexity"]))
            families.append(source_family(song.source))
            if len(rows["window_id"]) >= 200_000:
                flush()
    flush()
    writer.close()
    # Second pass: complexity buckets need the corpus-wide quantiles.
    family_counts = Counter(families)
    weights = [1.0 / family_counts[f] for f in families]
    edges = labels.complexity_edges(complexities, weights)
    out_schema = SCHEMA.append(pa.field("cplx", pa.int8()))
    final = pq.ParquetWriter(out / "windows.parquet", out_schema, compression="zstd")
    n_rows = 0
    for batch in pq.ParquetFile(tmp).iter_batches(batch_size=200_000):
        cx = batch.column("complexity").to_pylist()
        buckets = pa.array([labels.complexity_bucket(x, edges) for x in cx], pa.int8())
        final.write_batch(pa.RecordBatch.from_arrays([*batch.columns, buckets], schema=out_schema))
        n_rows += batch.num_rows
    final.close()
    tmp.unlink()
    summary = {
        "seconds": round(time.time() - t0, 1),
        "windows": n_rows,
        "complexity_edges": edges,
        "songs_in": dict(stats.songs_in),
        "songs_kept": dict(stats.songs_kept),
        "dropped_unparseable": dict(stats.dropped_unparseable),
        "dropped_key_confidence": dict(stats.dropped_key),
        "dropped_short": dict(stats.dropped_short),
        "windows_by_source": dict(stats.windows),
        "duplicates_by_source": dict(stats.duplicates),
        "parse_failure_rate": {s: parse_stats.rate(s) for s in parse_stats.symbols},
        "parse_symbols": dict(parse_stats.symbols),
        "top_parse_failures": {s: c.most_common(50) for s, c in parse_stats.failed_symbols.items()},
        "detected_modes": dict(stats.detected_modes),
        "key_confidence_hist": _hist(stats.key_confidence, 20),
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=1))
    return summary


def _hist(xs: list[float], bins: int) -> list[int]:
    h = [0] * bins
    for x in xs:
        h[min(int(x * bins), bins - 1)] += 1
    return h


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--raw", type=Path, default=Path("data/raw"))
    ap.add_argument("--out", type=Path, default=Path("data/processed"))
    ap.add_argument("--limit", type=int, default=None, help="cap Chordonomicon songs (testing)")
    args = ap.parse_args(argv)
    s = run(args.raw, args.out, args.limit)
    print(
        json.dumps(
            {k: s[k] for k in ("seconds", "windows", "complexity_edges", "windows_by_source")},
            indent=1,
        )
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
