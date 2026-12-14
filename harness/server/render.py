"""Turn generated chords into what the page and listening packs need: symbols, numerals,
voiced notes and durations."""

from __future__ import annotations

import uuid
from dataclasses import asdict
from typing import Any

from harness.server.engine import render_events, voice
from harness.server.systems import Settings, System
from ml.core.chord import Chord
from ml.core.format import chord_symbol, roman_numeral
from ml.core.key import Key, Mode
from ml.voicing_stub import Voicing

DEFAULT_DURATION = 16  # one 4/4 bar per chord when the model gives no durations


def sounding(c: Chord, v: Voicing, tonic: int) -> Chord:
    """The chord as played: a bass the voicing engine chose becomes a slash bass."""
    if v.bass is None or v.bass < 0:
        return c
    return Chord(c.degree, c.quality, c.extensions, (v.bass - tonic) % 12, c.duration)


def voicing_params(s: Settings, n: int) -> dict[str, Any]:
    out: dict[str, Any] = {
        "smoothness": s.smoothness,
        "inversions": not s.root_position,
        "bass_inversions": s.bass_inversions,
    }
    if s.overrides:
        ov = list(s.overrides)[:n] + [("auto", 0)] * max(0, n - len(s.overrides))
        out["overrides"] = [{"bass": b, "shift": sh} for b, sh in ov]
    return out


def render(system: System, s: Settings, seed: int, chords: list[Chord]) -> dict[str, Any]:
    key = Key(s.tonic, Mode(s.mode))
    n = len(chords)
    natural = s.harmonic_rhythm == "natural" and all(c.duration for c in chords)
    if natural:
        durs: list[float] = [float(c.duration or 0) for c in chords]
        bars = max(1, round(sum(durs) / 16))
    else:  # even: the bars split equally (one bar per chord when bars is auto)
        bars = s.bars or n * DEFAULT_DURATION // 16
        durs = [bars * 16 / n] * n
    vparams = voicing_params(s, len(chords))
    voicings = voice(chords, s.tonic, s.voicing, s.voices, s.complexity or 3, extra=vparams)
    rendered = render_events(
        chords,
        s.tonic,
        {"style": s.voicing, "voices": s.voices, "complexity": s.complexity or 3, **vparams},
        s.pattern,
        {
            "swing": s.swing,
            "syncopation": s.syncopation,
            "humanize_ms": s.humanize_ms,
            "feel": s.feel,
            "feel_amount": s.feel_amount,
            "strum_ms": s.strum_ms,
            "bass_mode": s.bass_mode,
            "variation": s.variation,
            "tempo_bpm": s.bpm,
            "seed": seed,
        },
        bars=bars,
        harmonic_rhythm="model" if natural else "even",
    )
    return {
        "events": rendered[0] if rendered else None,
        "loop_ppq": rendered[1] if rendered else None,
        "id": uuid.uuid4().hex[:12],
        "system": system.name,
        "model_version": system.version,
        "settings": asdict(s),
        "seed": seed,
        "chords": [
            {
                "chord": c.to_json(),
                # Shown with the bass actually played (engine inversions and overrides).
                "symbol": chord_symbol(sounding(c, v, s.tonic), key),
                "roman": roman_numeral(sounding(c, v, s.tonic), key),
                "notes": list(v.upper),
                "bass": v.bass,
                "duration": d,
            }
            for c, v, d in zip(chords, voicings, durs, strict=True)
        ],
    }
