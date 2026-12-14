"""Parse raw iReal Pro charts (`irealb://` URLs) into timed chord symbols.

Format notes (iReal Pro's de-facto format, as implemented by several open-source readers):

- A URL holds songs separated by '===' (the last part may be a playlist name). Each song is
  'title=composer==style=key==music==bpm=repeats'.
- `music` starts with the magic prefix '1r34LbKcu7' and is scrambled in 50-char blocks; after
  unscrambling, 'XyQ' is three empty cells, 'LZ' a barline and 'Kcl' a "repeat bar" sign.
- The chart is a grid of cells: every chord, every space, 'p' (slash) and 'n' (N.C.) takes one
  cell. Within a bar, a chord lasts from its cell to the next chord's cell, so cell counting
  gives beat positions ("C^7 A-7 " = two beats each).
- Bars: | [ ] { } Z; '{...}' repeats with endings N1/N2/N3; 'x' repeats the previous bar,
  'r' the previous two. Markup that takes no cell: *A (section), T44 (time), <comment>,
  s/l (small/large), f (fermata), Y (spacer), Q/S (coda/segno), U (end), ',' (separator).
  '(...)' after a chord is an alternate chord shown above it, which we ignore.
- D.C./D.S./coda jumps are not followed; the chart plays through once with its repeats.
"""

from __future__ import annotations

import re
import urllib.parse
from dataclasses import dataclass, field
from fractions import Fraction

MUSIC_PREFIX = "1r34LbKcu7"


@dataclass(frozen=True, slots=True)
class TimedSymbol:
    symbol: str  # iReal chord text, e.g. 'C-7', 'G7b9/B'; 'NC' for no chord
    duration: Fraction  # in 16th notes
    bar: int  # index of the (expanded) bar where the chord starts
    section: str | None = None  # section mark (A, B, i, v, ...) starting at this chord


@dataclass(slots=True)
class IRealSong:
    title: str
    composer: str
    style: str
    key: str  # e.g. 'Bb', 'C-' (minor)
    music: str  # unscrambled chart text
    bpm: int = 0
    chords: list[TimedSymbol] = field(default_factory=list)
    meter: tuple[int, int] = (4, 4)


def _obfusc50(s: str) -> str:
    chars = list(s)
    for i in range(5):
        chars[49 - i], chars[i] = s[i], s[49 - i]
    for i in range(10, 24):
        chars[49 - i], chars[i] = s[i], s[49 - i]
    return "".join(chars)


def unscramble(music: str) -> str:
    """Undo iReal's block scrambling and substitutions."""
    if music.startswith(MUSIC_PREFIX):
        music = music[len(MUSIC_PREFIX) :]
    out, rest = [], music
    while len(rest) > 50:
        block, rest = rest[:50], rest[50:]
        out.append(block if len(rest) < 2 else _obfusc50(block))
    out.append(rest)
    text = "".join(out)
    return text.replace("XyQ", "   ").replace("LZ", " |").replace("Kcl", "| x")


def parse_url(url: str) -> list[IRealSong]:
    """All songs in one irealb:// (or irealbook://) URL."""
    raw = urllib.parse.unquote(url.strip())
    raw = re.sub(r"^irealb(ook)?://", "", raw)
    songs = []
    for part in raw.split("==="):
        fields = part.split("=")
        if len(fields) < 7 or MUSIC_PREFIX not in part:
            continue  # playlist name or junk
        music_idx = next((i for i, f in enumerate(fields) if f.startswith(MUSIC_PREFIX)), None)
        if music_idx is None:
            continue
        title, composer = fields[0], fields[1]
        style = fields[3] if len(fields) > 3 else ""
        key = fields[4] if len(fields) > 4 else ""
        bpm_s = fields[music_idx + 2] if len(fields) > music_idx + 2 else ""
        song = IRealSong(
            title=title.strip(),
            composer=composer.strip(),
            style=style.strip(),
            key=key.strip(),
            music=unscramble(fields[music_idx]),
            bpm=int(bpm_s) if bpm_s.isdigit() else 0,
        )
        songs.append(song)
    return songs


# --------------------------------------------------------------------------------------
# Chart parsing

_CHORD = re.compile(r"[A-GW][b#]?(?:sus|alt|add|[+\-^\dhob#])*(?:\*[^*]*\*)?(?:/[A-G][b#]?)?")
_TIME = re.compile(r"T(\d)(\d)")
_ENDING = re.compile(r"N(\d)")
_COMMENT = re.compile(r"<[^>]*>")
_ALT = re.compile(r"\([^)]*\)")
_SECTION = re.compile(r"\*[A-Za-z]")


@dataclass(slots=True)
class _Bar:
    cells: list[str | None]  # chord symbol at a cell, 'p' continuation, or None (empty)
    start_repeat: bool = False
    end_repeat: bool = False
    ending: int = 0
    repeat_prev: int = 0  # 1 = 'x', 2 = 'r'
    meter: tuple[int, int] = (4, 4)
    section: str | None = None


def _meter(num: int, den: int) -> tuple[int, int]:
    if (num, den) == (1, 2):
        return (12, 8)
    return (num, den)


def _tokenize_bars(music: str) -> list[_Bar]:
    s = _COMMENT.sub("", music)
    s = _ALT.sub("", s)
    bars: list[_Bar] = []
    cur = _Bar(cells=[])
    meter = (4, 4)
    pending_start = False
    pending_ending = 0
    i = 0

    def close(end_repeat: bool = False) -> None:
        nonlocal cur, pending_start, pending_ending
        cur.end_repeat = cur.end_repeat or end_repeat
        only_empty = all(c is None for c in cur.cells)
        # Empty cells right after a '}' only align the next ending in iReal's grid.
        # The two-bar repeat sign 'r' is written 'r|XyQ': its second bar is empty.
        spacer = (
            only_empty
            and not cur.repeat_prev
            and bool(bars)
            and (bars[-1].end_repeat or bars[-1].repeat_prev == 2)
        )
        carried = None
        if (cur.cells or cur.repeat_prev) and not spacer:
            bars.append(cur)
        else:
            carried = cur.section  # '*A' written before a barline belongs to the next bar
            if end_repeat and bars:
                bars[-1].end_repeat = True
        cur = _Bar(cells=[], meter=meter, section=carried)
        if pending_start:
            cur.start_repeat, pending_start = True, False
        if pending_ending:
            cur.ending, pending_ending = pending_ending, 0

    while i < len(s):
        c = s[i]
        if c in "|[]Z":
            close()
            i += 1
        elif c == "{":
            close()
            cur.start_repeat = True
            i += 1
        elif c == "}":
            close(end_repeat=True)
            i += 1
        elif m := _TIME.match(s, i):
            meter = _meter(int(m.group(1)), int(m.group(2)))
            cur.meter = meter
            i = m.end()
        elif m := _ENDING.match(s, i):
            if cur.cells:
                pending_ending = int(m.group(1))
            else:
                cur.ending = int(m.group(1))
            i = m.end()
        elif m := _SECTION.match(s, i):
            cur.section = m.group()[1]
            i = m.end()
        elif c in "xr" and all(cell is None for cell in cur.cells):
            cur.repeat_prev = 1 if c == "x" else 2
            i += 1
        elif c == " ":
            cur.cells.append(None)
            i += 1
        elif c == "p":
            cur.cells.append("p")
            i += 1
        elif c == "n":
            cur.cells.append("NC")
            i += 1
        elif (m := _CHORD.match(s, i)) and m.end() > i:
            sym = re.sub(r"\*[^*]*\*", "", m.group())
            cur.cells.append(sym)
            i = m.end()
        else:  # markup without a cell: s l f Y Q S U , and anything unknown
            i += 1
    close()
    return bars


def _expand(bars: list[_Bar]) -> list[_Bar]:
    """Play repeats and endings once through; resolve 'x'/'r' bar repeats."""
    out: list[_Bar] = []
    i, start, passes = 0, 0, 1
    guard = 0
    while i < len(bars) and guard < 10_000:
        guard += 1
        b = bars[i]
        if b.start_repeat and passes == 1 and (i != start or not out):
            start = i
        if b.ending == 1 and passes >= 2:
            # Skip the whole first ending: it runs up to and including the '}' bar.
            j = i
            while j < len(bars) and not bars[j].end_repeat:
                j += 1
            i, passes, start = j + 1, 1, j + 1
            continue
        if b.repeat_prev:
            n = b.repeat_prev
            src = out[-n:] if len(out) >= n else out[-1:]
            out.extend(_Bar(cells=list(x.cells), meter=x.meter, section=x.section) for x in src)
        else:
            out.append(b)
        if b.end_repeat and passes == 1:
            passes, i = 2, start
            continue
        if b.end_repeat and passes >= 2:
            passes = 1
            start = i + 1
        i += 1
    return out


def chart_chords(music: str) -> tuple[list[TimedSymbol], tuple[int, int]]:
    """Timed chords of an unscrambled chart, with the (first) meter."""
    bars = _expand(_tokenize_bars(music))
    timed: list[tuple[str, Fraction, int, str | None]] = []  # symbol, start, bar, section
    pos = Fraction(0)
    for bar_idx, bar in enumerate(bars):
        num, den = bar.meter
        bar_len = Fraction(num * 16, den)
        n = len(bar.cells)
        if n:
            section = bar.section
            for k, cell in enumerate(bar.cells):
                if cell is None or cell == "p":
                    continue
                timed.append((cell, pos + bar_len * k / n, bar_idx, section))
                section = None
        pos += bar_len
    out: list[TimedSymbol] = []
    for j, (sym, start, bar_idx, section) in enumerate(timed):
        end = timed[j + 1][1] if j + 1 < len(timed) else pos
        if end > start:
            out.append(TimedSymbol(sym, end - start, bar_idx, section))
    meter = bars[0].meter if bars else (4, 4)
    return out, meter


def parse_song_chords(song: IRealSong) -> IRealSong:
    song.chords, song.meter = chart_chords(song.music)
    return song
