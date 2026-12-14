"""Collapse repeats and cut songs into training windows (spec step 5).

Sections come from explicit marks (iReal sections, Chordonomicon tags), key changes and N.C.
A section longer than 16 chords is cut where its harmony repeats (a period of 2-16 chords
repeated back to back), otherwise every 8 bars when timing is known, otherwise every 8
chords. Each chunk of 2-16 chords is a window; chunks of 8+ chords also yield their two
halves, so short (2-8 chord) progressions are well represented.
"""

from __future__ import annotations

from collections.abc import Sequence

from ml.core.chord import Chord

MIN_LEN, MAX_LEN = 2, 16


def collapse(chords: Sequence[Chord], starts: Sequence[bool]) -> tuple[list[Chord], list[bool]]:
    """Merge immediate repeats of the same harmony, summing durations. A section start is
    kept on the merged chord."""
    out: list[Chord] = []
    out_starts: list[bool] = []
    for c, s in zip(chords, starts, strict=True):
        if out and not s and out[-1].harmony_equals(c):
            prev = out[-1]
            if prev.duration is not None and c.duration is not None:
                out[-1] = prev.with_duration(prev.duration + c.duration)
            elif prev.duration is not None or c.duration is not None:
                out[-1] = prev.with_duration(None)
            continue
        out.append(c)
        out_starts.append(s)
    return out, out_starts


def sections(chords: Sequence[Chord], starts: Sequence[bool]) -> list[list[Chord]]:
    out: list[list[Chord]] = []
    cur: list[Chord] = []
    for c, s in zip(chords, starts, strict=True):
        if s and cur:
            out.append(cur)
            cur = []
        cur.append(c)
    if cur:
        out.append(cur)
    return out


def _repeat_period(seq: Sequence[Chord], i: int) -> int | None:
    for p in (8, 4, 16, 6, 12, 2, 3, 5, 7, 9, 10, 11, 13, 14, 15):
        if i + 2 * p > len(seq):
            continue
        if all(seq[i + k].harmony_equals(seq[i + p + k]) for k in range(p)):
            return p
    return None


def chunk(section: Sequence[Chord], bar_len: int, timing: bool) -> list[list[Chord]]:
    if len(section) <= MAX_LEN:
        return [list(section)]
    out: list[list[Chord]] = []
    i = 0
    while i < len(section):
        p = _repeat_period(section, i)
        if p is not None:
            n = p
        elif timing and all(c.duration is not None for c in section[i : i + MAX_LEN]):
            total, n = 0, 0
            while i + n < len(section) and n < MAX_LEN and total < 8 * bar_len:
                d = section[i + n].duration
                total += d if d is not None else bar_len
                n += 1
        else:
            n = 8
        out.append(list(section[i : i + n]))
        i += n
    return out


def windows(
    chords: Sequence[Chord], starts: Sequence[bool], bar_len: int = 16, timing: bool = False
) -> list[list[Chord]]:
    """All training windows of one song (after collapse)."""
    out: list[list[Chord]] = []
    for sec in sections(chords, starts):
        for ch in chunk(sec, bar_len, timing):
            if MIN_LEN <= len(ch) <= MAX_LEN:
                out.append(ch)
            if len(ch) >= 8:
                h = len(ch) // 2
                out += [ch[:h], ch[h:]]
    return [w for w in out if MIN_LEN <= len(w) <= MAX_LEN]
