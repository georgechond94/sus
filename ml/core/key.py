"""Keys, modes and progressions."""

from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from enum import StrEnum
from typing import Any

from ml.core.chord import Chord, ChordError


class Mode(StrEnum):
    """Declaration order is the MODE_* token order; never reorder."""

    MAJOR = "major"
    MINOR = "minor"
    DORIAN = "dorian"
    MIXOLYDIAN = "mixolydian"
    OTHER = "other"


# Scale degrees (semitones above the tonic). OTHER is treated as major for display.
MODE_SCALES: dict[Mode, tuple[int, ...]] = {
    Mode.MAJOR: (0, 2, 4, 5, 7, 9, 11),
    Mode.MINOR: (0, 2, 3, 5, 7, 8, 10),
    Mode.DORIAN: (0, 2, 3, 5, 7, 9, 10),
    Mode.MIXOLYDIAN: (0, 2, 4, 5, 7, 9, 10),
    Mode.OTHER: (0, 2, 4, 5, 7, 9, 11),
}

# Index of the mode's tonic within its parent major scale.
MODE_PARENT_STEP: dict[Mode, int] = {
    Mode.MAJOR: 0,
    Mode.MINOR: 5,
    Mode.DORIAN: 1,
    Mode.MIXOLYDIAN: 4,
    Mode.OTHER: 0,
}


@dataclass(frozen=True, slots=True)
class Key:
    tonic: int  # pitch class 0..11, C = 0
    mode: Mode = Mode.MAJOR

    def __post_init__(self) -> None:
        t = self.tonic
        if isinstance(t, bool) or not isinstance(t, int) or not 0 <= t <= 11:
            raise ChordError(f"tonic must be an int in 0..11, got {t!r}")
        object.__setattr__(self, "mode", Mode(self.mode))

    @property
    def scale(self) -> tuple[int, ...]:
        return MODE_SCALES[self.mode]

    def to_json(self) -> dict[str, Any]:
        return {"tonic": self.tonic, "mode": self.mode.value}

    @staticmethod
    def from_json(obj: Mapping[str, Any]) -> Key:
        return Key(tonic=obj["tonic"], mode=Mode(obj["mode"]))


@dataclass(frozen=True, slots=True)
class Meter:
    numerator: int = 4
    denominator: int = 4

    @property
    def sixteenths_per_bar(self) -> int:
        return self.numerator * 16 // self.denominator


@dataclass(frozen=True, slots=True, init=False)
class Progression:
    key: Key
    chords: tuple[Chord, ...]
    meter: Meter = Meter()

    def __init__(self, key: Key, chords: Sequence[Chord], meter: Meter | None = None) -> None:
        object.__setattr__(self, "key", key)
        object.__setattr__(self, "chords", tuple(chords))
        object.__setattr__(self, "meter", meter or Meter())

    def to_json(self) -> dict[str, Any]:
        return {
            "key": self.key.to_json(),
            "meter": [self.meter.numerator, self.meter.denominator],
            "chords": [c.to_json() for c in self.chords],
        }

    @staticmethod
    def from_json(obj: Mapping[str, Any]) -> Progression:
        num, den = obj.get("meter", [4, 4])
        return Progression(
            key=Key.from_json(obj["key"]),
            chords=[Chord.from_json(c) for c in obj["chords"]],
            meter=Meter(num, den),
        )
