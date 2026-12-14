"""Chord tones: which intervals (semitones above the root) a canonical chord contains.

Used by the harness's stand-in voicing, listening packs and evaluation. The real voicing
engine (engine-cpp/voicing, M5) decides which of these to actually play.
"""

from __future__ import annotations

from ml.core.chord import Chord, Extension, Quality

Q, E = Quality, Extension

BASE: dict[Quality, tuple[int, ...]] = {
    Q.MAJ: (0, 4, 7), Q.MIN: (0, 3, 7), Q.DIM: (0, 3, 6), Q.AUG: (0, 4, 8),
    Q.SUS2: (0, 2, 7), Q.SUS4: (0, 5, 7), Q.DOM7: (0, 4, 7, 10), Q.MAJ7: (0, 4, 7, 11),
    Q.MIN7: (0, 3, 7, 10), Q.M7B5: (0, 3, 6, 10), Q.DIM7: (0, 3, 6, 9),
    Q.MINMAJ7: (0, 3, 7, 11), Q.MAJ6: (0, 4, 7, 9), Q.MIN6: (0, 3, 7, 9), Q.POWER: (0, 7),
    Q.DOM7SUS4: (0, 5, 7, 10),
}  # fmt: skip

EXTENSION_SEMITONES: dict[Extension, int] = {
    E.B9: 13, E.N9: 14, E.S9: 15, E.N11: 17, E.S11: 18, E.B13: 20, E.N13: 21,
    E.ADD9: 14, E.ADD11: 17,
}  # fmt: skip


def chord_tones(c: Chord) -> list[int]:
    """Root-relative semitones, low to high: the base chord plus its extensions. Whether an
    altered tension replaces the natural 5th is left to the voicing engine."""
    tones = list(BASE[c.quality])
    tones += [EXTENSION_SEMITONES[e] for e in c.extensions]
    # An implied natural 9 under 11/13 on seventh chords (ADR 0002) is available but optional;
    # the stand-in voicing does not add it.
    return sorted(set(tones))


def pitch_classes(c: Chord, tonic: int = 0) -> list[int]:
    """Absolute pitch classes (C = 0), root first."""
    root = (tonic + c.degree) % 12
    seen: list[int] = []
    for t in chord_tones(c):
        pc = (root + t) % 12
        if pc not in seen:
            seen.append(pc)
    return seen


def bass_pitch_class(c: Chord, tonic: int = 0) -> int:
    return (tonic + (c.bass if c.bass is not None else c.degree)) % 12
