"""Corpus indexes the reranker needs (built from the training split):

- memorisation: hashes of every 6-chord run in the training windows (a sorted uint64 array here;
  a Bloom filter in the C++ device), so a candidate that copies 6+ chords is penalised;
- clichés: the 200 most frequent progressions per length (4-8 chords), for the cliché penalty;
- songs per run: how many training songs (group keys) contain each 6-chord run, so the M4
  report can separate copying a distinctive run from sharing common vocabulary (ADR 0020).

    uv run python -m ml.model.index  # artifacts/index/{runs6.npy,cliches.json,run_songs.npz}
"""

from __future__ import annotations

import json
from collections import Counter
from collections.abc import Sequence
from pathlib import Path

import numpy as np
import numpy.typing as npt
import pyarrow.parquet as pq

from ml.core.chord import Chord
from ml.core.codec import decode_chords, harmony_key

DATA = Path("data/processed/windows.parquet")
OUT = Path("artifacts/index")
RUN = 6
CLICHE_TOP = 200


def chord_key(c: Chord) -> str:
    return harmony_key([c])


def fnv1a64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for byte in data:
        h = ((h ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def run_hash(chords: Sequence[Chord]) -> int:
    """FNV-1a (64-bit) of the chords' harmony keys joined by '|' (mirrored in C++)."""
    return fnv1a64("|".join(chord_key(c) for c in chords).encode())


def runs(chords: Sequence[Chord], n: int = RUN) -> list[int]:
    return [run_hash(chords[i : i + n]) for i in range(len(chords) - n + 1)]


class CorpusIndex:
    def __init__(self, run_hashes: npt.NDArray[np.uint64], cliches: dict[int, set[str]]) -> None:
        self.run_hashes = run_hashes
        self.cliches = cliches

    @staticmethod
    def load(folder: Path = OUT) -> CorpusIndex:
        hashes = np.load(folder / "runs6.npy")
        raw = json.loads((folder / "cliches.json").read_text())
        return CorpusIndex(hashes, {int(k): set(v) for k, v in raw.items()})

    def memorised(self, chords: Sequence[Chord]) -> bool:
        """True when any 6-chord run is copied from a training window."""
        hs = np.array(runs(chords), dtype=np.uint64)
        if len(hs) == 0:
            return False
        pos = np.searchsorted(self.run_hashes, hs)
        pos = np.minimum(pos, len(self.run_hashes) - 1)
        return bool((self.run_hashes[pos] == hs).any())

    def cliche(self, chords: Sequence[Chord]) -> bool:
        return harmony_key(chords) in self.cliches.get(len(chords), set())


def load_run_songs(folder: Path = OUT) -> tuple[npt.NDArray[np.uint64], npt.NDArray[np.int32]]:
    d = np.load(folder / "run_songs.npz")
    return d["hashes"], d["songs"]


def rarest_copy(
    chords: Sequence[Chord], hashes: npt.NDArray[np.uint64], songs: npt.NDArray[np.int32]
) -> int:
    """Fewest training songs that contain any of the progression's 6-chord runs; 0 when no
    run occurs in training. `hashes` are sorted as unsigned 64-bit values."""
    q = np.array(runs(chords), dtype=np.uint64)
    if len(q) == 0:
        return 0
    pos = np.minimum(np.searchsorted(hashes, q), len(hashes) - 1)
    hit = hashes[pos] == q
    return int(songs[pos][hit].min()) if hit.any() else 0


def song_counts(
    run_hashes: npt.NDArray[np.uint64], song_ids: npt.NDArray[np.int64]
) -> tuple[npt.NDArray[np.uint64], npt.NDArray[np.int32]]:
    """Distinct songs per run, sorted by hash as unsigned values (searchsorted needs that;
    sorting the int64 view would put the top half of the range first)."""
    pairs = np.unique(np.stack([run_hashes.view(np.int64), song_ids], axis=1), axis=0)
    hashes, counts = np.unique(pairs[:, 0].view(np.uint64), return_counts=True)
    return hashes, counts.astype(np.int32)


def build(data: Path = DATA, out: Path = OUT) -> None:
    t = pq.read_table(data, columns=["chords", "group_key"], filters=[("split", "=", "train")])
    all_runs: set[int] = set()
    counts: dict[int, Counter[str]] = {n: Counter() for n in range(4, 9)}
    songs: dict[str, int] = {}
    run_list: list[int] = []
    song_list: list[int] = []
    for text, group in zip(
        t.column("chords").to_pylist(), t.column("group_key").to_pylist(), strict=True
    ):
        chords = decode_chords(text)
        rs = runs(chords)
        all_runs.update(rs)
        song = songs.setdefault(group, len(songs))
        run_list += rs
        song_list += [song] * len(rs)
        if 4 <= len(chords) <= 8:
            counts[len(chords)][harmony_key(chords)] += 1
    out.mkdir(parents=True, exist_ok=True)
    hashes, per_run = song_counts(
        np.array(run_list, dtype=np.uint64), np.array(song_list, dtype=np.int64)
    )
    np.savez(out / "run_songs.npz", hashes=hashes, songs=per_run)
    np.save(out / "runs6.npy", np.array(sorted(all_runs), dtype=np.uint64))
    cliches = {n: [k for k, _ in c.most_common(CLICHE_TOP)] for n, c in counts.items()}
    (out / "cliches.json").write_text(json.dumps(cliches))
    print(f"{len(all_runs):,} distinct 6-chord runs; clichés for lengths {sorted(cliches)}")


if __name__ == "__main__":
    build()
