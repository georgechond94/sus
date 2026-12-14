"""Chordonomicon v2 adapter (CC BY-NC 4.0; see SOURCES.md).

User-scraped chord charts: no timing, no key (detected later), section tags like
'<verse_1>', genre metadata. Roots spell sharps as 's' (Fs7, Csmin).
"""

from __future__ import annotations

import csv
from collections.abc import Iterator
from pathlib import Path

from ml.data.records import Event, ParseStats, RawSong, symbol_parser
from ml.data.styles import style_from_text

FILE = Path("chordonomicon/chordonomicon_v2.csv")
SOURCE = "chordonomicon"


def iter_songs(raw_dir: Path, stats: ParseStats, limit: int | None = None) -> Iterator[RawSong]:
    csv.field_size_limit(10**9)
    parse = symbol_parser(SOURCE, "chordonomicon", stats)
    with open(raw_dir / FILE, newline="", encoding="utf-8") as f:
        for i, row in enumerate(csv.DictReader(f)):
            if limit is not None and i >= limit:
                break
            events: list[Event] = []
            section: str | None = None
            for tok in row["chords"].split():
                if tok.startswith("<") and tok.endswith(">"):
                    section = tok[1:-1]
                    continue
                ok, chord = parse(tok)
                events.append(Event(tok if ok else "?" + tok, chord, None, section=section))
                section = None
            if not events:
                continue
            genre = " | ".join(
                x for x in (row.get("main_genre"), row.get("rock_genre"), row.get("genres")) if x
            )
            year = row.get("release_date", "")[:4]
            yield RawSong(
                source=SOURCE,
                song_id=row["id"],
                events=events,
                title=None,
                artist=row.get("artist_id") or None,
                genre=genre or None,
                year=int(year) if year.isdigit() else None,
                key=None,
                timing=False,
                # No genre metadata at all (37% of rows): style unknown -> STYLE_any in training.
                style=style_from_text(
                    row.get("main_genre"), row.get("rock_genre"), row.get("genres")
                )
                if genre
                else None,
                weight=0.7,
            )
