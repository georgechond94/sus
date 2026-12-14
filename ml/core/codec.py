"""Compact text form of a chord sequence, used as a Parquet column.

    "2,min7,9,,8;7,dom7,b9+b13,11,8"   (degree,quality,ext+ext,bass,duration; ...)

Empty fields mean no extensions / root position / unknown duration. Round-trips exactly.
"""

from __future__ import annotations

from collections.abc import Sequence

from ml.core.chord import Chord, Extension, Quality


def encode_chords(chords: Sequence[Chord]) -> str:
    parts = []
    for c in chords:
        ext = "+".join(e.value for e in c.extensions)
        bass = "" if c.bass is None else str(c.bass)
        dur = "" if c.duration is None else str(c.duration)
        parts.append(f"{c.degree},{c.quality.value},{ext},{bass},{dur}")
    return ";".join(parts)


def decode_chords(text: str) -> list[Chord]:
    if not text:
        return []
    out = []
    for part in text.split(";"):
        deg, qual, ext, bass, dur = part.split(",")
        out.append(
            Chord(
                int(deg),
                Quality(qual),
                tuple(Extension(e) for e in ext.split("+")) if ext else (),
                int(bass) if bass else None,
                int(dur) if dur else None,
            )
        )
    return out


def harmony_key(chords: Sequence[Chord]) -> str:
    """The sequence without durations: the de-duplication key."""
    return encode_chords([c.with_duration(None) for c in chords])
