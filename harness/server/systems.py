"""Progression generators the harness (and listening packs) can call, behind one interface."""

from __future__ import annotations

import hashlib
import importlib
import pickle
from dataclasses import dataclass
from pathlib import Path
from typing import Protocol

from ml.baseline.markov import MODEL_PATH, MarkovModel, generate, reroll
from ml.core.chord import Chord
from ml.core.controls import HarmonicRhythm
from ml.data.rhythm_patterns import RhythmPatterns
from ml.model.controls import bar_choices


@dataclass(frozen=True, slots=True)
class Settings:
    length: int = 4
    style: str | None = None  # None = auto
    complexity: int | None = None  # 1..5, None = auto
    mode: str = "major"
    loop: bool = False
    surprise: float = 0.0  # 0..1 (used by the transformer from M4)
    tonic: int = 0  # display/playback transposition only
    voicing: str = "auto"  # voicing style (engine-cpp/voicing)
    voices: int = 4
    smoothness: float = 1.0  # voice-leading weight 0..2
    root_position: bool = False  # upper voices never inverted
    bass_inversions: float = 0.5  # 0..1: engine may put 3rd/5th/7th in the bass
    # Per-chord overrides, one per chord: {"bass": auto|root|third|fifth|seventh, "shift": int}
    overrides: tuple[tuple[str, int], ...] | None = None
    pattern: str = "sustain"  # presets/patterns/<name>.json
    swing: float = 0.5
    syncopation: float = 0.17
    feel: str = "laid_back"
    feel_amount: float = 1.0
    humanize_ms: float = 0.0
    strum_ms: float = 0.0
    bass_mode: str = "root"
    # Harmonic rhythm: "natural" = chord lengths from the model (or, for systems without
    # lengths, from patterns in the data); "even" = every chord the same length.
    harmonic_rhythm: str = "natural"
    bars: int = 0  # total bars of 4/4; 0 = auto (from pace, or one bar per chord when even)
    pace: str = "medium"  # slow / medium / fast, used when bars is auto
    variation: float = 0.0
    bpm: float = 96.0


class System(Protocol):
    name: str
    version: str

    def generate(self, s: Settings, seed: int) -> list[Chord]: ...

    def reroll(
        self, s: Settings, chords: list[Chord], locked: list[bool], seed: int
    ) -> list[Chord]: ...


def _file_version(path: Path) -> str:
    h = hashlib.sha256(path.read_bytes()).hexdigest()[:12]
    return f"{path.parent.name}-{h}"


class MarkovSystem:
    name = "markov"

    def __init__(self, path: Path = MODEL_PATH) -> None:
        with open(path, "rb") as f:
            self.model: MarkovModel = pickle.load(f)
        self.version = _file_version(path)
        self.rhythms = RhythmPatterns.load()

    def _timed(self, s: Settings, chords: list[Chord], seed: int) -> list[Chord]:
        """The Markov model has no lengths: take a harmonic-rhythm pattern from the data."""
        if s.harmonic_rhythm != "natural" or self.rhythms is None:
            return chords
        choices = bar_choices(len(chords), s.bars or None, HarmonicRhythm(s.pace), s.loop)
        durs = self.rhythms.sample(len(chords), choices, seed, s.style)
        if durs is None:
            return chords
        return [c.with_duration(d) for c, d in zip(chords, durs, strict=True)]

    def generate(self, s: Settings, seed: int) -> list[Chord]:
        chords = generate(self.model, s.length, seed, s.style, s.complexity, s.loop, mode=s.mode)
        return self._timed(s, chords, seed)

    def reroll(
        self, s: Settings, chords: list[Chord], locked: list[bool], seed: int
    ) -> list[Chord]:
        new = reroll(self.model, chords, locked, seed, s.style, s.complexity, mode=s.mode)
        if all(c.duration for c in chords):  # re-rolling harmony keeps the rhythm
            return [c.with_duration(old.duration) for c, old in zip(new, chords, strict=True)]
        return self._timed(s, new, seed)


def available_systems() -> dict[str, System]:
    systems: dict[str, System] = {}
    if MODEL_PATH.exists():
        systems["markov"] = MarkovSystem()
    try:  # the transformer arrives in M3
        module = importlib.import_module("ml.model.system")
        t = module.TransformerSystem.load_default()
        if t is not None:
            systems["transformer"] = t
    except ImportError:
        pass
    return systems
