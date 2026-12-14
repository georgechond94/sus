"""Raw song records produced by the source adapters (step 1 of the pipeline)."""

from __future__ import annotations

from collections import Counter
from collections.abc import Callable
from dataclasses import dataclass, field
from fractions import Fraction
from functools import lru_cache

from ml.core.controls import Style
from ml.core.key import Mode
from ml.data.parse_chord import ChordParseError, ParsedChord, parse_chord
from ml.data.parse_roman import parse_roman


@dataclass(slots=True)
class Event:
    """One chord occurrence. `chord` is None for N.C.; `symbol` is kept for tracing."""

    symbol: str
    chord: ParsedChord | None
    duration: Fraction | None  # 16th notes; None when the source has no musical timing
    section: str | None = None  # section label starting at this event, if known
    key: tuple[int, Mode] | None = None  # local key in force at this event, if annotated


@dataclass(slots=True)
class RawSong:
    source: str  # adapter name, e.g. 'ireal-forum', 'hooktheory', 'choco/billboard'
    song_id: str
    events: list[Event]
    title: str | None = None
    artist: str | None = None
    genre: str | None = None  # raw genre text from the source
    year: int | None = None
    key: tuple[int, Mode] | None = None  # annotated global key; None = detect
    meter: tuple[int, int] = (4, 4)
    timing: bool = False  # True when durations are musical (beats), not seconds
    style: Style | None = None
    weight: float = 1.0  # source quality weight used at training time


@dataclass(slots=True)
class ParseStats:
    """Per-source symbol counts and failures (strict mode)."""

    symbols: Counter[str] = field(default_factory=Counter)
    failures: Counter[str] = field(default_factory=Counter)
    failed_symbols: dict[str, Counter[str]] = field(default_factory=dict)

    def record(self, source: str, symbol: str, ok: bool) -> None:
        self.symbols[source] += 1
        if not ok:
            self.failures[source] += 1
            self.failed_symbols.setdefault(source, Counter())[symbol] += 1

    def rate(self, source: str) -> float:
        n = self.symbols[source]
        return self.failures[source] / n if n else 0.0


@lru_cache(maxsize=200_000)
def _cached(symbol: str, dialect: str) -> ParsedChord | ChordParseError | None:
    try:
        if dialect.startswith("roman-"):
            return parse_roman(symbol, dialect.removeprefix("roman-"))
        return parse_chord(symbol, dialect)
    except (ChordParseError, ValueError, KeyError, IndexError) as e:
        return ChordParseError(str(e))


def symbol_parser(
    source: str, dialect: str, stats: ParseStats
) -> Callable[[str], tuple[bool, ParsedChord | None]]:
    """A parser for one source that records every outcome in `stats`."""

    def parse(symbol: str) -> tuple[bool, ParsedChord | None]:
        result = _cached(symbol, dialect)
        ok = not isinstance(result, ChordParseError)
        stats.record(source, symbol, ok)
        return ok, (None if isinstance(result, ChordParseError) else result)

    return parse
