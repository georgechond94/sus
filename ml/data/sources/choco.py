"""ChoCo v1.0.0 adapter: the expert/curated partitions, parsed from their *original* notation.

ChoCo's converted Harte labels are lossy for several partitions (e.g. Nottingham 'D/f+' became
'/b3', Jazz Corpus 'D%7' became a dominant), so each partition is read in its native dialect.
Audio-aligned partitions are timed in seconds: their durations are dropped (no DUR tokens).
"""

from __future__ import annotations

import json
import zipfile
from collections.abc import Iterator
from dataclasses import dataclass
from fractions import Fraction
from pathlib import Path
from typing import Any

from ml.core.controls import Style
from ml.core.key import Mode
from ml.data.keys import parse_key_text
from ml.data.records import Event, ParseStats, RawSong, symbol_parser
from ml.data.styles import style_from_text

ZIP = Path("choco/choco-v1.0.0.zip")


@dataclass(frozen=True, slots=True)
class Partition:
    namespace: str
    dialect: str
    beats: bool  # True: score timing in beats; False: audio timing in seconds
    style: Style | None  # None: map from the file's genre metadata
    weight: float
    subdir: str = "/choco/jams/"
    flat_minus_keys: bool = False


PARTITIONS: dict[str, Partition] = {
    "billboard": Partition("chord", "harte", False, Style.POP, 1.5),
    "isophonics": Partition("chord", "harte", False, Style.POP, 1.5),
    "rwc-pop": Partition("chord", "harte", False, Style.POP, 1.5),
    "uspop2002": Partition("chord", "harte", False, Style.POP, 1.2),
    "robbie-williams": Partition("chord", "harte", False, Style.POP, 1.2),
    "chordify": Partition("chord", "harte", False, Style.POP, 1.0),
    "jaah": Partition("chord", "harte", False, Style.JAZZ, 1.5),
    "weimar": Partition("chord_weimar", "weimar", False, Style.JAZZ, 1.5),
    "schubert-winterreise": Partition(
        "chord_harte", "harte", True, Style.CINEMATIC, 1.0, subdir="/choco/score/jams/"
    ),
    "real-book": Partition("chord", "harte", True, Style.JAZZ, 1.5),
    "biab-internet-corpus": Partition("chord_harte", "harte", True, None, 1.0),
    "wikifonia": Partition("chord_m21_leadsheet", "m21", True, None, 1.0, flat_minus_keys=True),
    "nottingham": Partition("chord_m21_abc", "abc", True, Style.FOLK, 1.0, flat_minus_keys=True),
    "jazz-corpus": Partition("chord_jparser_harte", "jazzcorpus", True, Style.JAZZ, 1.5),
    "rock-corpus": Partition("chord_roman", "roman-rock", True, Style.ROCK, 1.5),
    "when-in-rome": Partition("chord_roman", "roman-m21", True, Style.CINEMATIC, 1.0),
    "mozart-piano-sonatas": Partition("chord_roman", "roman-dcml", True, Style.CINEMATIC, 1.0),
}


def _annotation(j: dict[str, Any], namespace: str) -> list[dict[str, Any]] | None:
    for a in j["annotations"]:
        if a["namespace"] == namespace:
            return list(a["data"])
    return None


def _key_regions(j: dict[str, Any], flat_minus: bool) -> list[tuple[float, tuple[int, Mode]]]:
    data = _annotation(j, "key_mode") or []
    out = []
    for x in data:
        k = parse_key_text(str(x["value"]), flat_minus=flat_minus)
        if k is not None:
            out.append((float(x["time"]), k))
    return sorted(out, key=lambda r: r[0])


def _meter(j: dict[str, Any]) -> tuple[int, int]:
    data = _annotation(j, "timesig")
    if data:
        v = data[0]["value"]
        if isinstance(v, dict) and v.get("numerator") and v.get("denominator"):
            return int(v["numerator"]), int(v["denominator"])
    return (4, 4)


def iter_songs(raw_dir: Path, stats: ParseStats) -> Iterator[RawSong]:
    z = zipfile.ZipFile(raw_dir / ZIP)
    names = sorted(z.namelist())
    for part, cfg in PARTITIONS.items():
        source = f"choco/{part}"
        parse = symbol_parser(source, cfg.dialect, stats)
        prefix = f"/partitions/{part}{cfg.subdir}"
        for name in names:
            if prefix not in name or not name.endswith(".jams"):
                continue
            j = json.loads(z.read(name))
            data = _annotation(j, cfg.namespace)
            if not data:
                continue
            regions = _key_regions(j, cfg.flat_minus_keys)
            meter = _meter(j)
            events = []
            for x in data:
                sym = str(x["value"])
                ok, chord = parse(sym)
                dur: Fraction | None = None
                if cfg.beats:
                    dur = Fraction(float(x["duration"])).limit_denominator(48) * Fraction(
                        16, meter[1]
                    )
                    if dur <= 0:
                        continue
                t = float(x["time"])
                local = [k for start, k in regions if start <= t + 1e-6]
                key = local[-1] if local else (regions[0][1] if regions else None)
                events.append(Event(sym if ok else "?" + sym, chord, dur, key=key))
            if not events:
                continue
            meta = j.get("file_metadata", {})
            sandbox = j.get("sandbox", {})
            performers = str(sandbox.get("performers", ""))
            genre = str(sandbox.get("genre") or "")
            style = cfg.style or style_from_text(genre, default=Style.OTHER)
            year = str(sandbox.get("release_year") or "")
            yield RawSong(
                source=source,
                song_id=name.rsplit("/", 1)[1].removesuffix(".jams"),
                events=events,
                title=str(meta.get("title") or "") or None,
                artist=performers.strip("[]'\"") or None,
                genre=genre or None,
                year=int(year) if year.isdigit() else None,
                key=events[0].key,
                meter=meter,
                timing=cfg.beats,
                style=style,
                weight=cfg.weight,
            )
