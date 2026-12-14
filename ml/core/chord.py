"""Canonical key-relative chord representation (see docs/DESIGN.md, "Chord representation").

A `Chord` is always canonical: construction normalises it, so two chords that sound the
same under our conventions compare equal. The C++ twin lives in engine-cpp/core/chord.hpp;
both are pinned by tests/golden/*.json. Normalisation rules are recorded in
docs/decisions/0002-canonical-chord.md.
"""

from __future__ import annotations

from collections.abc import Iterable, Mapping
from dataclasses import dataclass, field
from enum import StrEnum
from typing import Any


class Quality(StrEnum):
    """Chord quality. Declaration order is the QUAL_* token order; never reorder."""

    MAJ = "maj"
    MIN = "min"
    DIM = "dim"
    AUG = "aug"
    SUS2 = "sus2"
    SUS4 = "sus4"
    DOM7 = "dom7"
    MAJ7 = "maj7"
    MIN7 = "min7"
    M7B5 = "m7b5"
    DIM7 = "dim7"
    MINMAJ7 = "minmaj7"
    MAJ6 = "maj6"
    MIN6 = "min6"
    POWER = "power"
    DOM7SUS4 = "dom7sus4"


class Extension(StrEnum):
    """Chord extension. Declaration order is the canonical order; never reorder."""

    B9 = "b9"
    N9 = "9"
    S9 = "#9"
    N11 = "11"
    S11 = "#11"
    B13 = "b13"
    N13 = "13"
    ADD9 = "add9"
    ADD11 = "add11"


QUALITIES: tuple[Quality, ...] = tuple(Quality)
EXTENSIONS: tuple[Extension, ...] = tuple(Extension)
_EXT_INDEX: dict[Extension, int] = {e: i for i, e in enumerate(EXTENSIONS)}

# Qualities with a seventh. On these, natural 9/11 are tensions; on all others they are adds.
SEVENTH_QUALITIES: frozenset[Quality] = frozenset(
    {
        Quality.DOM7,
        Quality.MAJ7,
        Quality.MIN7,
        Quality.M7B5,
        Quality.DIM7,
        Quality.MINMAJ7,
        Quality.DOM7SUS4,
    }
)


class ChordError(ValueError):
    """Raised for a chord that cannot exist (out-of-range degree, unknown quality, ...)."""


def sort_extensions(exts: Iterable[Extension]) -> tuple[Extension, ...]:
    return tuple(sorted(exts, key=_EXT_INDEX.__getitem__))


def canonical_extensions(quality: Quality, exts: Iterable[Extension]) -> tuple[Extension, ...]:
    """Apply the normalisation rules of ADR 0002 and return extensions in canonical order."""
    s = set(exts)
    if quality is Quality.POWER:
        return ()
    if quality in SEVENTH_QUALITIES:
        if Extension.ADD9 in s:
            s.discard(Extension.ADD9)
            s.add(Extension.N9)
        if Extension.ADD11 in s:
            s.discard(Extension.ADD11)
            s.add(Extension.N11)
        # A natural 9 is implied by a natural 11 or 13.
        if Extension.N9 in s and (Extension.N11 in s or Extension.N13 in s):
            s.discard(Extension.N9)
    else:
        if Extension.N9 in s:
            s.discard(Extension.N9)
            s.add(Extension.ADD9)
        if Extension.N11 in s:
            s.discard(Extension.N11)
            s.add(Extension.ADD11)
    return sort_extensions(s)


def _check_pc(value: int, what: str) -> int:
    # bool is an int subclass; reject it explicitly so JSON `true` never becomes degree 1.
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 11:
        raise ChordError(f"{what} must be an int in 0..11, got {value!r}")
    return value


@dataclass(frozen=True, slots=True)
class Chord:
    """A chord relative to the key's tonic. Always canonical after construction."""

    degree: int
    quality: Quality
    extensions: tuple[Extension, ...] = ()
    bass: int | None = None
    duration: int | None = field(default=None, compare=True)

    def __post_init__(self) -> None:
        _check_pc(self.degree, "degree")
        try:
            quality = Quality(self.quality)
        except ValueError as e:
            raise ChordError(f"unknown quality {self.quality!r}") from e
        raw = list(self.extensions)
        try:
            exts = [Extension(e) for e in raw]
        except ValueError as e:
            raise ChordError(f"unknown extension in {raw!r}") from e
        if len(set(exts)) != len(exts):
            raise ChordError(f"duplicate extension in {raw!r}")
        bass = self.bass
        if bass is not None:
            _check_pc(bass, "bass")
            if bass == self.degree:
                bass = None
        d = self.duration
        if d is not None and (isinstance(d, bool) or not isinstance(d, int) or d < 1):
            raise ChordError(f"duration must be a positive int (16th notes), got {d!r}")
        object.__setattr__(self, "quality", quality)
        object.__setattr__(self, "extensions", canonical_extensions(quality, exts))
        object.__setattr__(self, "bass", bass)

    def with_duration(self, duration: int | None) -> Chord:
        return Chord(self.degree, self.quality, self.extensions, self.bass, duration)

    def harmony_equals(self, other: Chord) -> bool:
        """Equality ignoring duration (same harmony)."""
        return (self.degree, self.quality, self.extensions, self.bass) == (
            other.degree,
            other.quality,
            other.extensions,
            other.bass,
        )

    def to_json(self) -> dict[str, Any]:
        return {
            "degree": self.degree,
            "quality": self.quality.value,
            "extensions": [e.value for e in self.extensions],
            "bass": self.bass,
            "duration": self.duration,
        }

    @staticmethod
    def from_json(obj: Mapping[str, Any]) -> Chord:
        try:
            return Chord(
                degree=obj["degree"],
                quality=obj["quality"],
                extensions=tuple(obj.get("extensions", ())),
                bass=obj.get("bass"),
                duration=obj.get("duration"),
            )
        except KeyError as e:
            raise ChordError(f"missing field {e}") from e
