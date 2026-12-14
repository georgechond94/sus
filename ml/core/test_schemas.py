from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import pytest
from jsonschema import Draft202012Validator
from referencing import Registry, Resource

from ml.core.chord import Chord, Quality
from ml.core.key import Key, Mode, Progression

ROOT = Path(__file__).resolve().parents[2]
SCHEMAS = {p.name: json.loads(p.read_text()) for p in (ROOT / "schemas").glob("*.schema.json")}
REGISTRY: Registry[Any] = Registry().with_resources(
    (s["$id"], Resource.from_contents(s)) for s in SCHEMAS.values()
)


def _validator(name: str) -> Draft202012Validator:
    schema = SCHEMAS[name]
    Draft202012Validator.check_schema(schema)
    return Draft202012Validator(schema, registry=REGISTRY)


def _golden_chords() -> list[dict[str, Any]]:
    out = []
    for f in ("chords.json", "random.json"):
        data = json.loads((ROOT / "tests" / "golden" / f).read_text(encoding="utf-8"))
        out += [c["canonical"] for c in data["cases"]]
    return out


def test_every_canonical_golden_chord_matches_the_schema() -> None:
    v = _validator("chord.schema.json")
    for c in _golden_chords():
        v.validate(c)


def test_progression_json_matches_the_schema() -> None:
    p = Progression(Key(9, Mode.MINOR), [Chord(2, Quality.M7B5), Chord(7, Quality.DOM7)])
    _validator("progression.schema.json").validate(p.to_json())
    assert Progression.from_json(p.to_json()) == p


def test_schema_rejects_a_bad_quality() -> None:
    bad = {"degree": 0, "quality": "maj9", "extensions": [], "bass": None, "duration": None}
    with pytest.raises(Exception, match="maj9"):
        _validator("chord.schema.json").validate(bad)
