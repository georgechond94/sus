"""The transformer as a harness system (same interface as the Markov baseline)."""

from __future__ import annotations

import hashlib
from pathlib import Path

from ml.core.chord import Chord
from ml.core.controls import HarmonicRhythm, Style
from ml.core.key import Mode
from ml.model.controls import Composer, Request, load_composer

DEFAULT_CHECKPOINT = Path("artifacts/model/base/best.pt")


class TransformerSystem:
    name = "transformer"

    def __init__(self, composer: Composer, version: str) -> None:
        self.composer = composer
        self.version = version
        self.last_alternatives: list[list[Chord]] = []

    @staticmethod
    def load_default(checkpoint: Path = DEFAULT_CHECKPOINT) -> TransformerSystem | None:
        if not checkpoint.exists():
            return None
        digest = hashlib.sha256(checkpoint.read_bytes()).hexdigest()[:12]
        return TransformerSystem(load_composer(checkpoint), f"{checkpoint.parent.name}-{digest}")

    def _request(self, s: object, seed: int) -> Request:
        style = getattr(s, "style", None)
        return Request(
            length=int(getattr(s, "length", 4)),
            style=Style(style) if style in {x.value for x in Style} else None,
            complexity=getattr(s, "complexity", None),
            mode=Mode(getattr(s, "mode", "major")),
            loop=bool(getattr(s, "loop", False)),
            surprise=float(getattr(s, "surprise", 0.0)),
            guidance=float(getattr(s, "guidance", 1.0)),
            seed=seed,
            timing=getattr(s, "harmonic_rhythm", "natural") == "natural",
            bars=int(getattr(s, "bars", 0)) or None,
            pace=HarmonicRhythm(getattr(s, "pace", "medium")),
        )

    def generate(self, s: object, seed: int) -> list[Chord]:
        result = self.composer.compose(self._request(s, seed))
        self.last_alternatives = [a.candidate.chords for a in result.alternatives]
        return result.best.candidate.chords

    def reroll(self, s: object, chords: list[Chord], locked: list[bool], seed: int) -> list[Chord]:
        req = self._request(s, seed)
        req.chords, req.locked = chords, locked
        result = self.composer.compose(req)
        self.last_alternatives = [a.candidate.chords for a in result.alternatives]
        return result.best.candidate.chords
