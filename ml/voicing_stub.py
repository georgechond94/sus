"""Stand-in close voicing for the harness until the C++ voicing engine (M5) is bound.

Upper voices: chord tones in close position with the lowest note in E3..E4, choosing the
inversion that moves least from the previous chord (smooth voice leading). At most four upper
voices: the 5th is dropped first, then the root (the bass plays it). Bass: the bass note in
C2..B2, on its own channel.
"""

from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass

from ml.core.chord import Chord
from ml.core.tones import bass_pitch_class, chord_tones

LOW, HIGH = 52, 64  # lowest upper note lies in [E3, E4)
BASS_LOW = 36  # C2
MAX_UPPER = 4


@dataclass(frozen=True, slots=True)
class Voicing:
    upper: tuple[int, ...]  # MIDI notes, low to high
    bass: int


def _upper_pcs(c: Chord, tonic: int) -> list[int]:
    root = (tonic + c.degree) % 12
    tones = chord_tones(c)
    if len(tones) > MAX_UPPER and 7 in tones:
        tones.remove(7)
    if len(tones) > MAX_UPPER and 0 in tones:
        tones.remove(0)
    tones = tones[:MAX_UPPER] if len(tones) > MAX_UPPER else tones
    return [(root + t) % 12 for t in tones]


def _candidates(pcs: Sequence[int]) -> list[tuple[int, ...]]:
    out = []
    for i in range(len(pcs)):
        order = list(pcs[i:]) + list(pcs[:i])
        notes = []
        start = next(n for n in range(LOW, HIGH) if n % 12 == order[0])
        notes.append(start)
        for pc in order[1:]:
            n = notes[-1] + 1
            while n % 12 != pc:
                n += 1
            notes.append(n)
        out.append(tuple(notes))
    return out


def _distance(a: Sequence[int], b: Sequence[int]) -> int:
    return sum(min(abs(x - y) for y in b) for x in a) + sum(min(abs(x - y) for x in a) for y in b)


def voice(chords: Sequence[Chord], tonic: int = 0) -> list[Voicing]:
    out: list[Voicing] = []
    prev: tuple[int, ...] | None = None
    for c in chords:
        cands = _candidates(_upper_pcs(c, tonic))
        if prev is None:
            best = cands[0]
        else:
            last = prev
            best = min(cands, key=lambda v: _distance(last, v))
        bass = BASS_LOW + (bass_pitch_class(c, tonic) - BASS_LOW) % 12
        out.append(Voicing(best, bass))
        prev = best
    return out
