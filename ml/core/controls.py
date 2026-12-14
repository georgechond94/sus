"""Generation controls shared by labelling, training and sampling."""

from __future__ import annotations

from dataclasses import dataclass
from enum import StrEnum

from ml.core.key import Mode

MAX_CHORDS = 16
MAX_COMPLEXITY = 5


class Style(StrEnum):
    """Declaration order is the STYLE_* token order; never reorder."""

    POP = "pop"
    ROCK = "rock"
    FOLK = "folk"
    JAZZ = "jazz"
    BLUES = "blues"
    SOULRNB = "soulrnb"
    GOSPEL = "gospel"
    LATIN = "latin"
    ELECTRONIC = "electronic"
    CINEMATIC = "cinematic"
    OTHER = "other"


class HarmonicRhythm(StrEnum):
    """Declaration order is the HRHY_* token order; never reorder."""

    FAST = "fast"
    MEDIUM = "medium"
    SLOW = "slow"
    UNKNOWN = "unknown"


@dataclass(frozen=True, slots=True)
class Controls:
    """Control prefix values. `None` means "any" (unconditioned / control dropped)."""

    style: Style | None = None
    complexity: int | None = None
    mode: Mode | None = None
    length: int | None = None
    harmonic_rhythm: HarmonicRhythm | None = None
    loop: bool | None = None

    def __post_init__(self) -> None:
        c, n = self.complexity, self.length
        if c is not None and not 1 <= c <= MAX_COMPLEXITY:
            raise ValueError(f"complexity must be 1..{MAX_COMPLEXITY} or None, got {c}")
        if n is not None and not 1 <= n <= MAX_CHORDS:
            raise ValueError(f"length must be 1..{MAX_CHORDS} or None, got {n}")
