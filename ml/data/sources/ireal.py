"""iReal Pro adapter: raw irealb:// charts shipped inside the ChoCo zip (see SOURCES.md)."""

from __future__ import annotations

import csv
import hashlib
import io
import re
import zipfile
from collections.abc import Iterator
from pathlib import Path

from ml.core.controls import Style
from ml.data.ireal import IRealSong, parse_song_chords, parse_url
from ml.data.keys import parse_key_text
from ml.data.parse_chord import ParsedChord
from ml.data.records import Event, ParseStats, RawSong, symbol_parser
from ml.data.styles import style_from_text

CHOCO_ZIP = Path("choco/choco-v1.0.0.zip")
_FOLDER_STYLE = {
    "jazz": Style.JAZZ,
    "pop-rock-blues": Style.POP,
    "brazilian-latin": Style.LATIN,
    "bluegrass-country": Style.FOLK,
    "holiday-film-worship-classical-world": Style.OTHER,
    "jazz_playlists": Style.JAZZ,
    "pop_playlist": Style.POP,
    "brazilian_playlist": Style.LATIN,
    "latin_playlist": Style.LATIN,
    "blues_playlist": Style.BLUES,
    "country_playlist": Style.FOLK,
}
# iReal style names that say more about tempo/feel than genre: trust the folder for these.
_GENERIC = re.compile(r"^(ballad|slow|medium|moderat|even|waltz|straight|swing)", re.IGNORECASE)


def _style(ireal_style: str, folder: str) -> Style:
    folder_style = _FOLDER_STYLE.get(folder, Style.OTHER)
    if folder_style is Style.JAZZ and (_GENERIC.match(ireal_style) or not ireal_style):
        return Style.JAZZ
    return style_from_text(ireal_style, default=folder_style)


def _urls(z: zipfile.ZipFile) -> Iterator[tuple[str, str, bool]]:
    """(url, folder, curated) for every chart URL in the zip."""
    csv.field_size_limit(10**9)
    for name in sorted(z.namelist()):
        if "/ireal-pro/raw/forum/" in name and name.endswith(".csv"):
            folder = name.split("/raw/forum/")[1].split("/")[0]
            stream = io.TextIOWrapper(z.open(name), encoding="utf-8", errors="replace")
            for row in csv.DictReader(stream):
                if row.get("ireal_charts"):
                    yield row["ireal_charts"], folder, False
        elif "/ireal-pro/raw/playlists/" in name and name.endswith(".txt"):
            folder = name.rsplit("/", 1)[1].removesuffix(".txt")
            text = z.read(name).decode("utf-8", "replace")
            for part in text.split("irealb://")[1:]:
                yield "irealb://" + re.split(r"[\"'\s<]", part, maxsplit=1)[0], folder, True


def iter_songs(raw_dir: Path, stats: ParseStats) -> Iterator[RawSong]:
    z = zipfile.ZipFile(raw_dir / CHOCO_ZIP)
    seen: set[str] = set()
    # Curated playlists first, so their copy wins the de-duplication.
    for url, folder, curated in sorted(_urls(z), key=lambda u: not u[2]):
        for song in parse_url(url):
            digest = hashlib.sha1((song.title.lower() + "|" + song.music).encode()).hexdigest()
            if digest in seen:
                continue
            seen.add(digest)
            raw = _to_raw(song, folder, curated, digest, stats)
            if raw is not None:
                yield raw


def _to_raw(
    song: IRealSong, folder: str, curated: bool, digest: str, stats: ParseStats
) -> RawSong | None:
    source = "ireal-playlist" if curated else "ireal-forum"
    parse = symbol_parser(source, "ireal", stats)
    parse_song_chords(song)
    events: list[Event] = []
    prev: ParsedChord | None = None
    for ts in song.chords:
        sym = ts.symbol
        if sym.startswith("W"):  # invisible root: the previous chord over a new bass
            ok, bass_chord = parse("C" + sym[1:]) if "/" in sym else (False, None)
            if prev is None or bass_chord is None or bass_chord.bass is None:
                stats.record(source, sym, prev is not None and "/" not in sym)
                continue
            chord: ParsedChord | None = ParsedChord(
                prev.root, prev.quality, prev.extensions,
                None if bass_chord.bass == prev.root else bass_chord.bass,
            )  # fmt: skip
        else:
            ok, chord = parse(sym)
            if not ok:
                chord = None
                sym = "?" + sym
        events.append(Event(sym, chord, ts.duration, section=ts.section))
        if chord is not None:
            prev = chord
    if not events:
        return None
    return RawSong(
        source=source,
        song_id=digest[:16],
        events=events,
        title=song.title,
        artist=song.composer,
        genre=f"{folder}/{song.style}",
        key=parse_key_text(song.key),
        meter=song.meter,
        timing=True,
        style=_style(song.style, folder),
        weight=1.5 if curated else 1.0,
    )
