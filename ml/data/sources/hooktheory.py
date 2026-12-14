"""Hooktheory / TheoryTab adapter (SheetSage release, CC BY-NC-SA 3.0; see SOURCES.md).

Harmony is given as absolute root pitch class + root-position intervals + inversion, timed in
beats, with annotated keys (tonic + scale) and meters. No genre is given; Hooktheory is
overwhelmingly pop/rock/soundtrack, so songs default to 'pop'.
"""

from __future__ import annotations

import gzip
import json
from collections.abc import Iterator
from fractions import Fraction
from pathlib import Path
from typing import Any

from ml.core.controls import Style
from ml.core.key import Mode
from ml.data.parse_chord import ChordParseError, Interval, ParsedChord, _make
from ml.data.records import Event, ParseStats, RawSong

FILE = Path("hooktheory/Hooktheory.json.gz")
SOURCE = "hooktheory"

_SCALES = {
    (2, 2, 1, 2, 2, 2): Mode.MAJOR,
    (2, 1, 2, 2, 1, 2): Mode.MINOR,
    (2, 1, 2, 2, 2, 1): Mode.DORIAN,
    (2, 2, 1, 2, 2, 1): Mode.MIXOLYDIAN,
}
# Semitones above the root -> named interval, assuming tertian stacking.
_NAMES: dict[int, Interval] = {
    1: (9, -1), 2: (2, 0), 3: (3, -1), 4: (3, 0), 5: (4, 0), 6: (5, -1), 7: (5, 0),
    8: (5, 1), 9: (6, 0), 10: (7, -1), 11: (7, 0), 13: (9, -1), 14: (9, 0), 15: (9, 1),
    16: (3, 0), 17: (11, 0), 18: (11, 1), 19: (5, 0), 20: (13, -1), 21: (13, 0), 22: (7, -1),
}  # fmt: skip


def chord_from_intervals(root: int, intervals: list[int], inversion: int) -> ParsedChord:
    tones = [0]
    for step in intervals:
        tones.append(tones[-1] + step)
    names: set[Interval] = set()
    has_third = any(t % 12 in (3, 4) for t in tones[1:3])
    for t in tones[1:]:
        if t not in _NAMES:
            raise ChordParseError(f"interval {t} out of range")
        name = _NAMES[t]
        if t == 8 and not has_third:
            name = (13, -1)
        if t in (2, 5) and has_third:  # a 2nd/4th next to a third is a colour tone
            name = (9, 0) if t == 2 else (11, 0)
        if t == 9 and any(x in (10, 11) for x in tones):
            name = (13, 0)
        names.add(name)
    # Diminished seventh: 3+3+3 stacks a bb7 (9 semitones).
    if tones[1:4] == [3, 6, 9]:
        names.discard((6, 0))
        names.add((7, -2))
    if not 0 <= inversion < len(tones):
        raise ChordParseError(f"inversion {inversion} out of range")
    bass = None if inversion == 0 else (root + tones[inversion]) % 12
    return _make(root, names, bass)


def _beats_to_16ths(beats: float, beat_unit: int) -> Fraction:
    return Fraction(beats).limit_denominator(48) * Fraction(16, beat_unit)


def iter_songs(raw_dir: Path, stats: ParseStats) -> Iterator[RawSong]:
    with gzip.open(raw_dir / FILE) as f:
        data: dict[str, Any] = json.load(f)
    for hid, item in data.items():
        ann = item.get("annotations") or {}
        harmony = ann.get("harmony") or []
        keys = ann.get("keys") or []
        meters = ann.get("meters") or [{"beats_per_bar": 4, "beat_unit": 4}]
        if not harmony or not keys:
            continue
        beat_unit = int(meters[0].get("beat_unit", 4))
        key_changes = sorted(keys, key=lambda k: k["beat"])
        events: list[Event] = []
        for h in harmony:
            sym = f"{h['root_pitch_class']}:{h['root_position_intervals']}/{h['inversion']}"
            try:
                chord: ParsedChord | None = chord_from_intervals(
                    h["root_pitch_class"], list(h["root_position_intervals"]), h["inversion"]
                )
                stats.record(SOURCE, sym, True)
            except ChordParseError:
                stats.record(SOURCE, sym, False)
                chord, sym = None, "?" + sym
            local = [k for k in key_changes if k["beat"] <= h["onset"]] or key_changes[:1]
            k = local[-1]
            mode = _SCALES.get(tuple(k["scale_degree_intervals"]), Mode.OTHER)
            dur = _beats_to_16ths(h["offset"] - h["onset"], beat_unit)
            if dur <= 0:
                continue
            events.append(Event(sym, chord, dur, key=(int(k["tonic_pitch_class"]) % 12, mode)))
        if not events:
            continue
        meta = item.get("hooktheory", {})
        first_key = events[0].key
        yield RawSong(
            source=SOURCE,
            song_id=hid,
            events=events,
            title=str(meta.get("song", "")).replace("-", " ") or None,
            artist=str(meta.get("artist", "")).replace("-", " ") or None,
            genre=None,
            key=first_key,
            meter=(int(meters[0].get("beats_per_bar", 4)), beat_unit),
            timing=True,
            style=Style.POP,
            weight=1.5,
        )
