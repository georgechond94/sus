"""Parameter IDs are frozen (ADR 0026): saved Live sets, automation and MIDI mappings use them."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import pytest

from ml.device.amxd import build_patcher, engine_params
from ml.engine import ENGINE

pytestmark = pytest.mark.skipif(ENGINE is None, reason="run `make py-engine` first")

FROZEN = json.loads(
    (Path(__file__).parents[2] / "tests/golden/params_frozen.json").read_text(encoding="utf-8")
)


def current() -> list[dict[str, Any]]:
    out = []
    for s in engine_params():
        s = dict(s)
        s["options"] = s["options"].split("|") if s["options"] else []
        out.append(s)
    return out


def test_frozen_parameters_keep_their_id_name_kind_range_and_option_order() -> None:
    now = current()
    # Appended only: the frozen ones come first, in their order (the engine stores by index).
    assert [s["id"] for s in now[: len(FROZEN["engine"])]] == [f["id"] for f in FROZEN["engine"]]
    by_id = {s["id"]: s for s in now}
    for f in FROZEN["engine"]:
        s = by_id[f["id"]]
        assert s["label"] == f["label"], f["id"]  # Live's parameter name (automation, mapping)
        assert s["kind"] == f["kind"], f["id"]
        assert s["min"] == f["min"], f["id"]
        if f["kind"] == "enum":  # options may be added at the end, never moved or renamed
            assert s["options"][: len(f["options"])] == f["options"], f["id"]
            assert s["max"] == len(s["options"]) - 1, f["id"]
        else:
            assert s["max"] == f["max"], f["id"]


def test_every_parameter_is_frozen_once_added() -> None:
    # A new parameter must be appended to the fixture in the same change.
    assert [s["id"] for s in current()] == [f["id"] for f in FROZEN["engine"]]


def test_device_only_controls_keep_their_live_names() -> None:
    names = {
        b["box"]["varname"]: b["box"]["saved_attribute_attributes"]["valueof"]["parameter_longname"]
        for b in build_patcher()["patcher"]["boxes"]
        if b["box"].get("parameter_enable") and "varname" in b["box"]
    }
    for f in FROZEN["device_only"]:
        assert names.get(f["varname"]) == f["name"], f
