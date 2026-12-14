"""The C++ engine (pybind11 module built by `make py-engine`), shared by the harness and the
reranker, with the Python stand-in voicing as a fallback when the module is not built."""

from __future__ import annotations

import importlib
import sys
from collections.abc import Sequence
from pathlib import Path
from types import ModuleType

from ml.core.chord import Chord
from ml.voicing_stub import Voicing
from ml.voicing_stub import voice as stub_voice

_BUILD = Path(__file__).resolve().parents[1] / "engine-cpp" / "build-py" / "python"


def _load() -> ModuleType | None:
    if str(_BUILD) not in sys.path:
        sys.path.insert(0, str(_BUILD))
    try:
        return importlib.import_module("chordgen_engine")  # compiled; no stubs
    except ImportError:
        return None


ENGINE = _load()
VOICING_STYLES: list[str] = list(ENGINE.VOICING_STYLES) if ENGINE else ["close"]


PATTERNS_DIR = Path(__file__).resolve().parents[1] / "presets" / "patterns"


def pattern_names() -> list[str]:
    return sorted(p.stem for p in PATTERNS_DIR.glob("*.json"))


def render_events(
    chords: Sequence[Chord],
    tonic: int,
    voicing: dict[str, object],
    pattern: str,
    perform: dict[str, object],
    bars: int,
    harmonic_rhythm: str | None = None,
) -> tuple[list[dict[str, object]], float] | None:
    """MIDI events (PPQ) for one pass of the progression, or None without the C++ engine.

    The pass is the loop's steady state, as the device plays it from the second time round:
    the window [L, 2L) of a three-pass render, shifted to 0. It includes notes ringing in from
    the previous pass (a pushed last chord is tied over the downbeat, ADR 0011). Events marked
    `first` are for the very first pass only: the notes already sounding at the loop start
    (what the device's chase sends on transport start)."""
    if ENGINE is None or pattern not in pattern_names():
        return None
    text = (PATTERNS_DIR / f"{pattern}.json").read_text()
    rendered: list[dict[str, object]] = ENGINE.render(
        [c.to_json() for c in chords],
        tonic,
        voicing,
        text,
        perform,
        {
            "bars": bars,
            "harmonic_rhythm": harmonic_rhythm
            or ("model" if all(c.duration for c in chords) else "even"),
        },
        3,
    )
    mode = harmonic_rhythm or ("model" if all(c.duration for c in chords) else "even")
    if mode == "model" and all(c.duration for c in chords):  # loop = the chords' lengths
        length = sum(float(c.duration or 0) for c in chords) / 4.0
    else:
        length = float(bars) * 4.0  # 4/4
    return steady_pass(rendered, length), length


def steady_pass(events: Sequence[dict[str, object]], length: float) -> list[dict[str, object]]:
    """Events of [length, 2*length) shifted to 0, plus `first` note-ons for what is sounding at
    `length` (replaying everything before it; a note-off exactly there counts)."""
    eps = 1e-9

    def ppq(e: dict[str, object]) -> float:
        return float(e["ppq"])  # type: ignore[arg-type]

    sounding: dict[tuple[object, object], object] = {}
    for e in events:
        t = ppq(e)
        if t > length + eps or (t >= length - eps and e["type"] != "off"):
            continue
        key = (e["channel"], e["note"])
        if e["type"] == "on":
            sounding[key] = e["value"]
        elif e["type"] == "off":
            sounding.pop(key, None)
    first: list[dict[str, object]] = [
        {"ppq": 0.0, "type": "on", "channel": ch, "note": note, "value": vel, "first": True}
        for (ch, note), vel in sorted(
            sounding.items(), key=lambda kv: (str(kv[0][0]), str(kv[0][1]))
        )
    ]
    window = [
        {**e, "ppq": ppq(e) - length} for e in events if length - eps <= ppq(e) < 2 * length - eps
    ]
    return first + window


def voice(
    chords: Sequence[Chord],
    tonic: int,
    style: str = "auto",
    voices: int = 4,
    complexity: int = 3,
    extra: dict[str, object] | None = None,
) -> list[Voicing]:
    """`extra`: smoothness, inversions, bass_inversions, overrides (see engine-cpp/voicing)."""
    if ENGINE is None:
        return stub_voice(chords, tonic)
    params: dict[str, object] = {"style": style, "voices": voices, "complexity": complexity}
    params.update(extra or {})
    out = ENGINE.voice([c.to_json() for c in chords], tonic, params)
    return [Voicing(tuple(v["notes"]), v["bass"]) for v in out]
