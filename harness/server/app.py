"""Harness API (FastAPI). Start with `make harness`, then open http://localhost:8765.

Ratings and A/B choices are appended to ratings.jsonl with the full settings, seed and model
version, so every rated progression can be reproduced.
"""

from __future__ import annotations

import json
import random
import time
import uuid
from pathlib import Path
from typing import Any, Literal

from fastapi import FastAPI, HTTPException
from fastapi.responses import FileResponse, Response
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field

from harness.server.engine import ENGINE, VOICING_STYLES, pattern_names
from harness.server.midi import progression_midi
from harness.server.render import render
from harness.server.systems import Settings, System, available_systems
from ml.core.chord import Chord

ROOT = Path(__file__).resolve().parents[2]
RATINGS = ROOT / "ratings.jsonl"
PACKS = ROOT / "data" / "packs"
WEB = ROOT / "harness" / "web" / "dist"

app = FastAPI(title="chordgen harness")
SYSTEMS: dict[str, System] = {}
AB_PAIRS: dict[str, dict[str, Any]] = {}


@app.on_event("startup")
def _load() -> None:
    SYSTEMS.update(available_systems())


class OverrideIn(BaseModel):
    bass: Literal["auto", "root", "third", "fifth", "seventh"] = "auto"
    shift: int = Field(0, ge=-4, le=4)


class SettingsIn(BaseModel):
    length: int = Field(4, ge=1, le=16)
    style: str | None = None
    complexity: int | None = Field(None, ge=1, le=5)
    mode: str = "major"
    loop: bool = False
    surprise: float = Field(0.0, ge=0.0, le=1.0)
    tonic: int = Field(0, ge=0, le=11)
    voicing: str = "auto"
    voices: int = Field(4, ge=3, le=6)
    smoothness: float = Field(1.0, ge=0.0, le=2.0)
    root_position: bool = False
    bass_inversions: float = Field(0.5, ge=0.0, le=1.0)
    overrides: list[OverrideIn] | None = None
    pattern: str = "sustain"
    swing: float = Field(0.5, ge=0.5, le=0.75)
    syncopation: float = Field(0.17, ge=0.0, le=1.0)
    feel: Literal["straight", "laid_back", "on_top", "pocket"] = "laid_back"
    feel_amount: float = Field(1.0, ge=0.0, le=2.0)
    humanize_ms: float = Field(0.0, ge=0.0, le=25.0)
    strum_ms: float = Field(0.0, ge=0.0, le=120.0)
    bass_mode: str = "root"
    harmonic_rhythm: Literal["natural", "even"] = "natural"
    bars: int = Field(0, ge=0, le=16)
    pace: Literal["slow", "medium", "fast"] = "medium"
    variation: float = Field(0.0, ge=0.0, le=1.0)
    bpm: float = Field(96.0, ge=40.0, le=240.0)

    def settings(self) -> Settings:
        d = self.model_dump()
        ov = d.pop("overrides")
        return Settings(**d, overrides=tuple((o["bass"], o["shift"]) for o in ov) if ov else None)


class GenerateIn(BaseModel):
    system: str = "markov"
    settings: SettingsIn = SettingsIn()
    seed: int | None = None
    chords: list[dict[str, Any]] | None = None  # current progression, for re-roll
    locked: list[bool] | None = None


def _system(name: str) -> System:
    if name not in SYSTEMS:
        raise HTTPException(404, f"system {name!r} not available (have: {sorted(SYSTEMS)})")
    return SYSTEMS[name]


@app.get("/api/systems")
def systems() -> dict[str, Any]:
    return {
        "systems": [{"name": n, "version": s.version} for n, s in SYSTEMS.items()],
        "voicing_styles": VOICING_STYLES,
        "patterns": pattern_names(),
        "engine": ENGINE is not None,
    }


@app.post("/api/generate")
def generate(req: GenerateIn) -> dict[str, Any]:
    system = _system(req.system)
    s = req.settings.settings()
    seed = req.seed if req.seed is not None else random.randrange(1 << 31)
    if req.chords and req.locked and any(req.locked):
        current = [Chord.from_json(c) for c in req.chords]
        if len(req.locked) != len(current):
            raise HTTPException(400, "locked must match chords")
        chords = system.reroll(s, current, req.locked, seed)
    else:
        chords = system.generate(s, seed)
    return render(system, s, seed, chords)


class RenderIn(BaseModel):
    system: str = "markov"
    settings: SettingsIn = SettingsIn()
    seed: int
    chords: list[dict[str, Any]]


@app.post("/api/render")
def rerender(req: RenderIn) -> dict[str, Any]:
    """Re-voice and re-render a progression (voicing/rhythm settings changed, chords kept)."""
    chords = [Chord.from_json(c) for c in req.chords]
    return render(_system(req.system), req.settings.settings(), req.seed, chords)


class AbIn(BaseModel):
    systems: tuple[str, str] = ("transformer", "markov")
    settings: SettingsIn = SettingsIn()
    seed: int | None = None


@app.post("/api/ab")
def ab(req: AbIn) -> dict[str, Any]:
    """Two progressions from different systems at matched settings, in random order."""
    s = req.settings.settings()
    seed = req.seed if req.seed is not None else random.randrange(1 << 31)
    names = list(req.systems)
    random.shuffle(names)
    items = [render(_system(n), s, seed, _system(n).generate(s, seed)) for n in names]
    pair = uuid.uuid4().hex[:12]
    AB_PAIRS[pair] = {"a": items[0], "b": items[1]}
    blind = [{k: v for k, v in it.items() if k not in ("system", "model_version")} for it in items]
    return {"pair_id": pair, "a": blind[0], "b": blind[1]}


class AbChoice(BaseModel):
    pair_id: str
    choice: Literal["a", "b", "same"]


@app.post("/api/ab/choose")
def ab_choose(req: AbChoice) -> dict[str, Any]:
    pair = AB_PAIRS.pop(req.pair_id, None)
    if pair is None:
        raise HTTPException(404, "unknown or already-answered pair")
    winner = None if req.choice == "same" else pair[req.choice]["system"]
    _log({"kind": "ab", "choice": req.choice, "winner": winner, "a": pair["a"], "b": pair["b"]})
    return {"winner": winner, "a": pair["a"]["system"], "b": pair["b"]["system"]}


class RatingIn(BaseModel):
    progression: dict[str, Any]
    rating: int = Field(ge=1, le=5)
    word: str = ""
    pack: str | None = None
    item: int | None = None


@app.post("/api/rate")
def rate(req: RatingIn) -> dict[str, str]:
    _log({"kind": "rating", **req.model_dump()})
    return {"ok": "logged"}


@app.post("/api/midi")
def midi(progression: dict[str, Any]) -> Response:
    from ml.voicing_stub import Voicing

    chords = progression["chords"]
    data = progression_midi(
        [Voicing(tuple(c["notes"]), c["bass"]) for c in chords], [c["duration"] for c in chords]
    )
    disposition = 'attachment; filename="chordgen.mid"'
    return Response(data, media_type="audio/midi", headers={"Content-Disposition": disposition})


@app.get("/api/packs")
def packs() -> dict[str, list[str]]:
    return {"packs": sorted(p.name for p in PACKS.glob("*") if (p / "pack.json").exists())}


@app.get("/api/packs/{name}")
def pack(name: str) -> dict[str, Any]:
    path = PACKS / name / "pack.json"
    if not path.exists() or "/" in name:
        raise HTTPException(404, "no such pack")
    return json.loads(path.read_text())  # type: ignore[no-any-return]


def _log(record: dict[str, Any]) -> None:
    record["time"] = time.strftime("%Y-%m-%dT%H:%M:%S")
    with open(RATINGS, "a", encoding="utf-8") as f:
        f.write(json.dumps(record) + "\n")


if WEB.exists():
    app.mount("/assets", StaticFiles(directory=WEB / "assets"), name="assets")

    @app.get("/")
    def index() -> FileResponse:
        # Asset names are content-hashed; index.html must never be cached or a rebuilt page
        # keeps loading the old script.
        return FileResponse(WEB / "index.html", headers={"Cache-Control": "no-cache"})
