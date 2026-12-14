"""Builds the sus Max for Live device (working name chordgen) (ADR 0016).

The .amxd is generated, not hand-edited, so it stays in step with the engine: every parameter
comes from the C++ table (device/params.hpp, through the Python module), with its stable ID as
the live.* object's scripting name and its label as the Live parameter name.

    uv run python -m ml.device.amxd out/sus.amxd

Container format (checked against the devices that ship with Live 12): "ampf" + u32 4 +
"mmmm" (MIDI effect), "meta" + u32 4 + 4 zero bytes, "ptch" + u32 length + the patcher
JSON followed by a NUL.
"""

from __future__ import annotations

import argparse
import json
import shutil
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from ml.engine import ENGINE

DEVICE_HEIGHT = 169.0  # Live's device height in pixels
CELLS = 16

# The panel (ADR 0025, the approved mock-up): actions on the left; the card strip, the keyboard
# and the status line in the middle; the parameters on the right, one tab at a time.
ACTIONS_X, ACTIONS_W = 4.0, 100.0
MIDDLE_X, MIDDLE_W = 110.0, 470.0
TABS_X, TABS_W = 588.0, 332.0
GRID_ROWS, GRID_ROW_H = 7, 20.0
DEVICE_WIDTH = TABS_X + TABS_W + 4

# The parameter tabs, in order; each shows up to two columns of GRID_ROWS.
TABS: list[tuple[str, list[str]]] = [
    (
        "Generate",
        [
            "key",
            "mode",
            "style",
            "cplx",
            "surprise",
            "chords",
            "loop",
            "harm_rhythm",
            "bars",
            "pace",
        ],
    ),
    (
        "Voicing",
        [
            "voicing",
            "voices",
            "vdensity",
            "register",
            "spread",
            "smoothness",
            "melodic_top",
            "root_pos",
            "bass_mode",
            "bass_channel",
            "bass_inv",
        ],
    ),
    (
        "Rhythm",
        [
            "pattern",
            "syncopation",
            "feel",
            "feel_amount",
            "swing",
            "swing_grid",
            "strum",
            "strum_dir",
            "strum_curve",
            "density",
            "variation",
            "pedal",
        ],
    ),
    ("Dynamics", ["velocity", "accent", "dynamics", "humanize", "humanize_vel", "gate", "legato"]),
    ("Play", ["play_mode", "slot_layout", "latch", "key_zones", "vel_target", "mod_depth", "bend"]),
    ("Model", ["strength"]),
]
# The engine's info messages the patcher routes (outlet = index), then the ones it ignores
# (status lists for scripting and probes; routed so they don't reach the card strip).
ROUTE_USED = [
    "status",
    "state",
    "transport",
    "paramout",
    "history",
    "ratings",
    "kb",
    "clip",
    "notice",
    "taste",
    "favs",
]
ROUTE_UNUSED = ["chords", "locks", "lengths", "fallback", "model", "probe"]
# The scripts the device loads (ml/device/js), copied next to the .amxd.
SCRIPTS = ("sus_strip.js", "sus_keys.js", "sus_clip.js")
MS_PARAMS = {"strum", "humanize"}
UNIMPLEMENTED: set[str] = set()


@dataclass
class Patch:
    boxes: list[dict[str, Any]] = field(default_factory=list)
    lines: list[dict[str, Any]] = field(default_factory=list)

    def add(self, box: dict[str, Any]) -> str:
        box_id = f"obj-{len(self.boxes) + 1}"
        box["id"] = box_id
        self.boxes.append({"box": box})
        return box_id

    def obj(
        self,
        text: str,
        rect: tuple[float, float, float, float],
        ins: int,
        outs: int,
        outlettype: list[str] | None = None,
    ) -> str:
        return self.add(
            {
                "maxclass": "newobj",
                "text": text,
                "numinlets": ins,
                "numoutlets": outs,
                "outlettype": outlettype if outlettype is not None else [""] * outs,
                "patching_rect": list(rect),
            }
        )

    def msg(self, text: str, rect: tuple[float, float, float, float]) -> str:
        return self.add(
            {
                "maxclass": "message",
                "text": text,
                "numinlets": 2,
                "numoutlets": 1,
                "outlettype": [""],
                "patching_rect": list(rect),
            }
        )

    def connect(self, src: str, outlet: int, dst: str, inlet: int = 0) -> None:
        self.lines.append({"patchline": {"source": [src, outlet], "destination": [dst, inlet]}})


# A locked chord cell: Live's orange with dark text, whether or not the device is active.
LOCK_BG = [1.0, 0.71, 0.196, 1.0]
LOCK_TEXT = [0.08, 0.08, 0.08, 1.0]
LOCKED_COLOURS: dict[str, Any] = {
    "activebgoncolor": LOCK_BG,
    "bgoncolor": LOCK_BG,
    "activetextoncolor": LOCK_TEXT,
    "textoncolor": LOCK_TEXT,
}
# The chord sounding now: a blue-grey cell, or a lighter amber when it is also locked.
CELL_BG = [0.2, 0.2, 0.2, 1.0]
PLAY_BG = [0.26, 0.42, 0.55, 1.0]
PLAY_LOCK_BG = [1.0, 0.86, 0.5, 1.0]


def colours(bg: list[float], bg_on: list[float]) -> str:
    """Max messages setting a live.text cell's off and on (locked) backgrounds."""

    def c(v: list[float]) -> str:
        return " ".join(f"{x:g}" for x in v)

    return (
        f"activebgcolor {c(bg)}, bgcolor {c(bg)}, activebgoncolor {c(bg_on)}, bgoncolor {c(bg_on)}"
    )


def present(box: dict[str, Any], rect: tuple[float, float, float, float]) -> dict[str, Any]:
    box["presentation"] = 1
    box["presentation_rect"] = list(rect)
    return box


def label(
    p: Patch,
    text: str,
    prect: tuple[float, float, float, float],
    bold: bool = False,
    patch_xy: tuple[float, float] = (0.0, 0.0),
    varname: str | None = None,
    hidden: bool = False,
) -> str:
    box: dict[str, Any] = {
        "maxclass": "live.comment",
        "text": text,
        "numinlets": 1,
        "numoutlets": 0,
        "fontsize": 9.5 if bold else 9.0,
        "patching_rect": [patch_xy[0], patch_xy[1], prect[2], prect[3]],
    }
    if bold:
        box["fontface"] = 1
    if varname:
        box["varname"] = varname
    if hidden:
        box["hidden"] = 1
    return p.add(present(box, prect))


def control(
    spec: dict[str, Any], prect: tuple[float, float, float, float], patch_xy: tuple[float, float]
) -> dict[str, Any]:
    """The live.* object for one parameter, as Live stores it."""
    kind = spec["kind"]
    valueof: dict[str, Any] = {
        "parameter_longname": spec["label"],
        "parameter_shortname": spec["label"][:11],
        "parameter_initial_enable": 1,
        "parameter_initial": [spec["default"]],
    }
    if kind == "enum":
        options = spec["options"].split("|")
        valueof |= {"parameter_type": 2, "parameter_enum": options}
        cls, outs, types = "live.menu", 3, ["", "", "float"]
    elif kind == "toggle":
        valueof |= {"parameter_type": 2, "parameter_enum": ["off", "on"], "parameter_mmax": 1}
        cls, outs, types = "live.toggle", 1, [""]
    else:
        unit = 0 if kind == "int" else 2 if spec["id"] in MS_PARAMS else 1
        valueof |= {
            "parameter_type": 1 if kind == "int" else 0,
            "parameter_mmin": spec["min"],
            "parameter_mmax": spec["max"],
            "parameter_unitstyle": unit,
        }
        cls, outs, types = "live.numbox", 2, ["", "float"]
    box: dict[str, Any] = {
        "maxclass": cls,
        "varname": spec["id"],
        "numinlets": 1,
        "numoutlets": outs,
        "outlettype": types,
        "parameter_enable": 1,
        "patching_rect": [patch_xy[0], patch_xy[1], prect[2], prect[3]],
        "saved_attribute_attributes": {"valueof": valueof},
    }
    return present(box, prect)


def engine_params() -> list[dict[str, Any]]:
    if ENGINE is None:
        raise SystemExit("the engine's Python module isn't built: run `make py-engine`")
    params: list[dict[str, Any]] = ENGINE.params()
    return params


def build_patcher() -> dict[str, Any]:
    specs = {s["id"]: s for s in engine_params()}
    listed = [pid for _, ids in TABS for pid in ids]
    if len(listed) != len(set(listed)):
        raise SystemExit("a parameter is placed in two tabs")
    unknown = set(listed) - set(specs)
    if unknown:
        raise SystemExit(f"tabs list parameters the engine does not have: {sorted(unknown)}")
    for title, ids in TABS:
        if len(ids) > 2 * GRID_ROWS:
            raise SystemExit(f"tab {title} has more parameters than fit")
    missing = set(specs) - set(listed) - UNIMPLEMENTED
    if missing:
        raise SystemExit(f"parameters not placed in the device: {sorted(missing)}")

    p = Patch()
    # Engine and MIDI.
    engine = p.obj("sus~", (40, 420, 120, 22), 1, 2, ["int", ""])
    midiout = p.obj("midiout", (40, 470, 60, 22), 1, 0)
    p.connect(engine, 0, midiout)
    # Keys from Live: slot keys from C3 (play mode slot, or overriding the sequence).
    midiin = p.obj("midiin", (40, 20, 50, 22), 1, 1, ["int"])
    parse = p.obj("midiparse", (40, 50, 80, 22), 1, 8, ["", "", "", "int", "int", "", "int", ""])
    note = p.obj("prepend note", (40, 80, 90, 22), 1, 1)
    p.connect(midiin, 0, parse)
    p.connect(parse, 0, note)
    p.connect(note, 0, engine)
    # Expression (ADR 0022): controllers (mod wheel, sustain) and pitch bend (0..127).
    cc = p.obj("prepend cc", (140, 80, 80, 22), 1, 1)
    p.connect(parse, 2, cc)
    p.connect(cc, 0, engine)
    bend = p.obj("prepend bend", (230, 80, 90, 22), 1, 1)
    p.connect(parse, 5, bend)
    p.connect(bend, 0, engine)
    thisdevice = p.obj("live.thisdevice", (200, 20, 90, 22), 1, 3, ["bang", "int", "int"])
    init = p.msg("init", (200, 50, 40, 22))
    p.connect(thisdevice, 0, init)
    p.connect(init, 0, engine)
    # Live's tempo, from the Live API: Max's transport can say 120 while the set runs at 87.
    # When the device is ready: find live_set, observe its tempo; every change reaches the engine.
    tempo_init = p.obj("t b b", (300, 50, 40, 22), 1, 2, ["bang", "bang"])
    p.connect(thisdevice, 0, tempo_init)
    set_path = p.msg("path live_set", (300, 80, 90, 22))
    p.connect(tempo_init, 1, set_path)  # right first: the id, then the property
    live_path = p.obj("live.path", (300, 110, 70, 22), 1, 3, ["", "", ""])
    p.connect(set_path, 0, live_path)
    observe = p.msg("property tempo", (400, 80, 100, 22))
    p.connect(tempo_init, 0, observe)
    observer = p.obj("live.observer", (300, 140, 90, 22), 2, 2, ["", ""])
    p.connect(live_path, 0, observer, 1)
    p.connect(observe, 0, observer)
    tempo_msg = p.obj("prepend tempo", (300, 170, 90, 22), 1, 1)
    p.connect(observer, 0, tempo_msg)
    p.connect(tempo_msg, 0, engine)

    # What the engine says. Unmatched messages (cell, lit, strip, alts) go to the card strip
    # with their selector; the ones no panel object shows (ROUTE_UNUSED) end at the route.
    route_words = ROUTE_USED + ROUTE_UNUSED
    route = p.obj("route " + " ".join(route_words), (40, 520, 420, 22), 1, len(route_words) + 1)
    p.connect(engine, 1, route)
    status = label(p, "", (MIDDLE_X, 137, MIDDLE_W, 15), patch_xy=(260, 600))
    status_set = p.obj("prepend set", (260, 560, 80, 22), 1, 1)
    p.connect(route, ROUTE_USED.index("status"), status_set)
    p.connect(
        route, ROUTE_USED.index("notice"), status_set
    )  # a notice (saved, written, rated) replaces it until the next
    p.connect(status_set, 0, status)
    # What the device sees of Live's transport: "host <playing> <beat> <tempo>  audio <playing>
    # <beat> <blocks>" (troubleshooting; ADR 0016).
    host = label(p, "", (MIDDLE_X, 153, MIDDLE_W, 15), patch_xy=(260, 680))
    host_set = p.obj("prepend set host", (260, 640, 110, 22), 1, 1)
    p.connect(route, ROUTE_USED.index("transport"), host_set)
    p.connect(host_set, 0, host)

    # Device state (progression, edits, seed, model version) as a blob parameter: Live saves it
    # with the set and gives it back on load. "set" stores without output; on load, pattr
    # outputs the saved value, which restores the engine.
    state_set = p.obj("prepend set", (420, 560, 80, 22), 1, 1)
    p.connect(route, ROUTE_USED.index("state"), state_set)
    pattr = p.add(
        {
            "maxclass": "newobj",
            "text": "pattr chordgen_state",
            "varname": "chordgen_state",
            "numinlets": 1,
            "numoutlets": 3,
            "outlettype": ["", "", ""],
            "parameter_enable": 1,
            "patching_rect": [420, 600, 130, 22],
            "saved_attribute_attributes": {
                "valueof": {
                    "parameter_longname": "chordgen state",
                    "parameter_shortname": "state",
                    "parameter_type": 3,
                    "parameter_invisible": 1,
                    "parameter_initial_enable": 0,
                }
            },
        }
    )
    p.connect(state_set, 0, pattr)
    restore = p.obj("prepend restore", (420, 640, 100, 22), 1, 1)
    p.connect(pattr, 0, restore)
    p.connect(restore, 0, engine)

    # Actions (left column). Generate and Re-roll are Live parameters (MIDI-mappable, as
    # before); the rest are plain buttons.
    def button(
        name: str,
        text: str,
        prect: tuple[float, float, float, float],
        patch_xy: tuple[float, float],
        parameter: bool = False,
        extra: dict[str, Any] | None = None,
    ) -> str:
        box: dict[str, Any] = {
            "maxclass": "live.text",
            "text": text,
            "mode": 0,
            "varname": name,
            "numinlets": 1,
            "numoutlets": 2,
            "outlettype": ["", ""],
            "parameter_enable": 1 if parameter else 0,
            "fontsize": 9.0,
            "patching_rect": [patch_xy[0], patch_xy[1], prect[2], prect[3]],
            **(extra or {}),
        }
        if parameter:
            box["saved_attribute_attributes"] = {
                "valueof": {
                    "parameter_longname": text,
                    "parameter_shortname": text,
                    "parameter_type": 2,
                    "parameter_enum": ["off", "on"],
                    "parameter_mmax": 1,
                }
            }
        return p.add(present(box, prect))

    amber = [0.85, 0.65, 0.29, 1.0]
    dark = [0.08, 0.08, 0.08, 1.0]
    ax, aw, half, third = ACTIONS_X, ACTIONS_W, (ACTIONS_W - 3) / 2, (ACTIONS_W - 6) / 3
    actions: list[tuple[str, str, str, tuple[float, float, float, float], bool, str]] = [
        ("generate", "Generate", "generate", (ax, 4, aw, 24), True, "a new progression"),
        ("reroll", "Re-roll", "reroll", (ax, 31, aw, 18), True, "new chords, locked ones kept"),
        ("undo", "Undo", "undo", (ax, 52, half, 18), False, "the previous progression"),
        ("redo", "Redo", "redo", (ax + half + 3, 52, half, 18), False, "the next progression"),
        ("like", "Like", "rate 1", (ax, 73, third, 18), False, "log: you like this one"),
        ("nah", "Nah", "rate -1", (ax + third + 3, 73, third, 18), False, "log: not this one"),
        ("keep", "Keep", "rate 2", (ax + 2 * (third + 3), 73, third, 18), False, "log: a keeper"),
        ("toclip", "→ Clip", "clip", (ax, 94, half, 18), False, "write to the selected empty slot"),
        (
            "tomid",
            ".mid",
            "midifile",
            (ax + half + 3, 94, half, 18),
            False,
            "save to ~/Music/sus",
        ),
    ]
    buttons: dict[str, str] = {}
    for k, (name, text, cmd, prect, parameter, hint) in enumerate(actions):
        bx = 320.0 + 100 * k
        extra: dict[str, Any] = {"hint": hint}
        if name == "generate":
            extra |= {
                "activebgcolor": amber,
                "bgcolor": amber,
                "activetextcolor": dark,
                "textcolor": dark,
                "fontsize": 10.5,
            }
        btn = button(name, text, prect, (bx, 20), parameter, extra)
        buttons[name] = btn
        # Whatever a momentary live.text sends (bang, or 1 then 0), one command per click.
        filt = p.obj("route bang 1 0", (bx, 50, 90, 22), 1, 4)
        cmd_msg = p.msg(cmd, (bx, 80, 70, 22))
        p.connect(btn, 0, filt)
        p.connect(filt, 0, cmd_msg)
        p.connect(filt, 1, cmd_msg)
        p.connect(cmd_msg, 0, engine)
    # Undo / redo are greyed when there is nothing to step to: "history <undo> <redo>".
    history = p.obj("unpack 0 0", (320, 120, 70, 22), 1, 2, ["int", "int"])
    p.connect(route, ROUTE_USED.index("history"), history)
    for k, name in enumerate(("undo", "redo")):
        act = p.msg("active $1", (320 + 100 * k, 150, 60, 22))
        p.connect(history, k, act)
        p.connect(act, 0, buttons[name])
    # The cards' first line: chord names or Roman numerals (saved with the set, not automated).
    roman = p.add(
        present(
            {
                "maxclass": "live.text",
                "text": "Names: C  Dm",
                "texton": "Roman: I  ii",
                "mode": 1,
                "varname": "roman_first",
                "numinlets": 1,
                "numoutlets": 2,
                "outlettype": ["", ""],
                "parameter_enable": 1,
                "fontsize": 9.0,
                "hint": "show Roman numerals or chord names first on the cards",
                "patching_rect": [1250, 20, 90, 18],
                "saved_attribute_attributes": {
                    "valueof": {
                        "parameter_longname": "Roman first",
                        "parameter_shortname": "Roman",
                        "parameter_type": 2,
                        "parameter_enum": ["off", "on"],
                        "parameter_mmax": 1,
                        "parameter_invisible": 2,
                        "parameter_initial_enable": 1,
                        "parameter_initial": [0],
                    }
                },
            },
            (ax, 115, aw, 18),
        )
    )
    roman_msg = p.obj("prepend roman", (1250, 50, 90, 22), 1, 1)
    p.connect(roman, 0, roman_msg)
    p.connect(roman_msg, 0, engine)
    rated = label(p, "", (ax, 137, aw, 15), patch_xy=(1250, 120))
    rated_set = p.msg("set $1 rated", (1250, 90, 80, 22))
    p.connect(route, ROUTE_USED.index("ratings"), rated_set)
    p.connect(rated_set, 0, rated)

    # The card strip (jsui): cards, locks, alternatives; clicks go to the engine as commands
    # (audition, lock, option).
    def script_box(
        cls: str, file: str, prect: tuple[float, float, float, float], xy: tuple[float, float]
    ) -> str:
        box: dict[str, Any] = {
            "maxclass": cls,
            "filename": file,
            "numinlets": 1,
            "numoutlets": 1,
            "outlettype": [""],
            "parameter_enable": 0,
            "patching_rect": [xy[0], xy[1], prect[2], prect[3]],
        }
        if cls == "jsui":
            box["border"] = 0
            return p.add(present(box, prect))
        box["maxclass"] = "newobj"  # a js object is a plain object box: "js <file>"
        box["text"] = f"js {file}"
        box["patching_rect"] = [xy[0], xy[1], 140, 22]
        return p.add(box)

    strip = script_box("jsui", "sus_strip.js", (MIDDLE_X, 2, MIDDLE_W, 100), (40, 720))
    p.connect(route, len(route_words), strip)
    p.connect(strip, 0, engine)
    # The keyboard view (jsui): the notes the device sends, over the key zones.
    keys = script_box("jsui", "sus_keys.js", (MIDDLE_X, 105, MIDDLE_W, 30), (40, 860))
    kb = p.obj("prepend kb", (40, 830, 80, 22), 1, 1)
    p.connect(route, ROUTE_USED.index("kb"), kb)
    p.connect(kb, 0, keys)
    # The clip writer (js, Live API): "clip ..." from the engine; its notices to the status line.
    writer = script_box("js", "sus_clip.js", (0, 0, 0, 0), (560, 760))
    clip_msg = p.obj("prepend clip", (560, 720, 90, 22), 1, 1)
    p.connect(route, ROUTE_USED.index("clip"), clip_msg)
    p.connect(clip_msg, 0, writer)
    p.connect(writer, 0, route)

    # Parameters: a tab bar, then the chosen tab's grid (two columns); the other tabs' controls
    # and labels are hidden (thispatcher scripting).
    specs_tabs = [title for title, _ in TABS]
    tab = p.add(
        present(
            {
                "maxclass": "live.tab",
                "varname": "tabs",
                "num_lines_patching": 1,
                "num_lines_presentation": 1,
                "numinlets": 1,
                "numoutlets": 3,
                "outlettype": ["", "", "float"],
                "parameter_enable": 1,
                "fontsize": 9.0,
                "patching_rect": [40, 1200, 330, 18],
                "saved_attribute_attributes": {
                    "valueof": {
                        "parameter_longname": "Panel tab",
                        "parameter_shortname": "Tab",
                        "parameter_type": 2,
                        "parameter_enum": specs_tabs,
                        "parameter_mmax": len(specs_tabs) - 1,
                        "parameter_invisible": 2,
                        "parameter_initial_enable": 1,
                        "parameter_initial": [0],
                    }
                },
            },
            (TABS_X, 2, TABS_W, 16),
        )
    )
    controls: dict[str, str] = {}
    members: list[list[str]] = []  # per tab: the scripting names shown
    col_w = TABS_W / 2
    px, py = 40.0, 1260.0
    for t, (_, ids) in enumerate(TABS):
        names: list[str] = []
        for k, pid in enumerate(ids):
            spec = specs[pid]
            col, row = divmod(k, GRID_ROWS)
            x = TABS_X + col * col_w
            y = 22 + row * GRID_ROW_H
            lbl = f"label_{pid}"
            label(
                p,
                spec["label"],
                (x, y + 1, 72, 15),
                patch_xy=(px, py),
                varname=lbl,
                hidden=t != 0,
            )
            w = min(col_w - 78, 88.0) if spec["kind"] == "enum" else 44.0
            box = control(spec, (x + 74, y, w, 16), (px + 70, py))
            if t != 0:
                box["hidden"] = 1
            ctl = p.add(box)
            controls[pid] = ctl
            pre = p.obj(f"prepend param {pid}", (px + 70, py + 30, 110, 22), 1, 1)
            p.connect(ctl, 0, pre)
            p.connect(pre, 0, engine)
            names += [lbl, pid]
            px += 130
            if px > 1400:
                px, py = 40.0, py + 70
        members.append(names)
    # The Model tab: the user's own taste (ADR 0027): what it is, how much is learnt, a reset.
    model_note = "Like / Nah / Keep teach it your taste"
    label(
        p,
        model_note,
        (TABS_X, 46, TABS_W, 15),
        patch_xy=(px, py),
        varname="model_note",
        hidden=True,
    )
    taste = label(
        p,
        "Your taste: no ratings yet, so the model is unbiased",
        (TABS_X, 64, TABS_W, 15),
        patch_xy=(px, py + 30),
        varname="taste_info",
        hidden=True,
    )
    taste_set = p.obj("prepend set", (px, py + 60, 80, 22), 1, 1)  # the engine writes the text
    p.connect(route, ROUTE_USED.index("taste"), taste_set)
    p.connect(taste_set, 0, taste)
    reset = p.add(
        {
            "maxclass": "live.text",
            "text": "Reset my taste",
            "mode": 0,
            "varname": "reset_taste",
            "numinlets": 1,
            "numoutlets": 2,
            "outlettype": ["", ""],
            "parameter_enable": 0,
            "fontsize": 9.0,
            "hidden": 1,
            "hint": "back to the unbiased model (your ratings are archived, not deleted)",
            "patching_rect": [px + 220, py, 90, 18],
            "presentation": 1,
            "presentation_rect": [TABS_X, 84, 100, 18],
        }
    )
    reset_filt = p.obj("route bang 1 0", (px + 220, py + 30, 90, 22), 1, 4)
    reset_msg = p.msg("resettaste", (px + 220, py + 60, 70, 22))
    p.connect(reset, 0, reset_filt)
    p.connect(reset_filt, 0, reset_msg)
    p.connect(reset_filt, 1, reset_msg)
    p.connect(reset_msg, 0, engine)
    # Favourites (ADR 0028): a menu of the progressions kept (newest first); choosing one
    # brings it back; Remove forgets the one chosen.
    label(
        p,
        "Favourites",
        (TABS_X, 108, 56, 15),
        patch_xy=(px, py + 100),
        varname="favs_label",
        hidden=True,
    )
    menu = p.add(
        {
            "maxclass": "umenu",
            "varname": "favs_menu",
            "numinlets": 1,
            "numoutlets": 3,
            "outlettype": ["int", "", ""],
            "parameter_enable": 0,
            "items": [],
            "fontsize": 9.0,
            "hidden": 1,
            "hint": "the progressions you kept: choose one to bring it back",
            "patching_rect": [px, py + 160, 200, 18],
            "presentation": 1,
            "presentation_rect": [TABS_X + 58, 106, 206, 18],
        }
    )
    favs_in = p.obj("route clear", (px, py + 130, 80, 22), 1, 2)
    p.connect(route, ROUTE_USED.index("favs"), favs_in)
    cleared = p.obj("t b b", (px + 90, py + 130, 40, 22), 1, 2, ["bang", "bang"])
    p.connect(favs_in, 0, cleared)
    clear_msg = p.msg("clear", (px + 90, py + 160, 40, 22))
    p.connect(cleared, 0, clear_msg)
    p.connect(clear_msg, 0, menu)
    p.connect(favs_in, 1, menu)  # "append <name>"
    chosen = p.obj("int -1", (px + 220, py + 190, 50, 22), 2, 1, ["int"])
    forget = p.msg("-1", (px + 140, py + 160, 30, 22))  # a rebuilt menu has nothing chosen
    p.connect(cleared, 1, forget)
    p.connect(forget, 0, chosen, 1)
    recall = p.obj("prepend favourite", (px, py + 190, 110, 22), 1, 1)
    p.connect(menu, 0, recall)
    p.connect(recall, 0, engine)
    p.connect(menu, 0, chosen, 1)
    remove = p.add(
        {
            "maxclass": "live.text",
            "text": "Remove",
            "mode": 0,
            "varname": "favs_remove",
            "numinlets": 1,
            "numoutlets": 2,
            "outlettype": ["", ""],
            "parameter_enable": 0,
            "fontsize": 9.0,
            "hidden": 1,
            "hint": "remove the favourite chosen in the menu",
            "patching_rect": [px + 220, py + 130, 60, 18],
            "presentation": 1,
            "presentation_rect": [TABS_X + 270, 106, 58, 18],
        }
    )
    remove_filt = p.obj("route bang 1 0", (px + 220, py + 160, 90, 22), 1, 4)
    p.connect(remove, 0, remove_filt)
    p.connect(remove_filt, 0, chosen)
    p.connect(remove_filt, 1, chosen)
    unfav = p.obj("prepend unfavourite", (px + 220, py + 220, 120, 22), 1, 1)
    p.connect(chosen, 0, unfav)
    p.connect(unfav, 0, engine)
    members[-1] += [
        "model_note",
        "taste_info",
        "reset_taste",
        "favs_label",
        "favs_menu",
        "favs_remove",
    ]
    # The zones on the keyboard view follow the Key zones control.
    zones = p.obj("prepend zones", (1300, 1200, 90, 22), 1, 1)
    p.connect(controls["key_zones"], 0, zones)
    p.connect(zones, 0, keys)
    # Tab k: show its members, hide every other tab's.
    pick = p.obj(
        "sel " + " ".join(str(k) for k in range(len(TABS))), (400, 1200, 160, 22), 1, len(TABS) + 1
    )
    p.connect(tab, 0, pick)
    thispatcher = p.obj("thispatcher", (400, 1260, 80, 22), 1, 2, ["", ""])
    every = [n for names in members for n in names]
    for k, names in enumerate(members):
        shown = set(names)
        script = ", ".join(
            [f"script hide {n}" for n in every if n not in shown]
            + [f"script show {n}" for n in names]
        )
        show = p.msg(script, (400 + 60 * k, 1230, 50, 22))
        p.connect(pick, k, show)
        p.connect(show, 0, thispatcher)

    # Parameters the engine changed itself (key switch G1: latch), set on their controls
    # without output: "paramout <id> <value>".
    echo_ids = [pid for _, ids in TABS for pid in ids]
    echo = p.obj("route " + " ".join(echo_ids), (40, 1600, 600, 22), 1, len(echo_ids) + 1)
    p.connect(route, ROUTE_USED.index("paramout"), echo)
    for k, pid in enumerate(echo_ids):
        setter = p.obj("prepend set", (40 + 90 * (k % 15), 1630 + 30 * (k // 15), 80, 22), 1, 1)
        p.connect(echo, k, setter)
        p.connect(setter, 0, controls[pid])

    width = DEVICE_WIDTH
    return {
        "patcher": {
            "fileversion": 1,
            "appversion": {
                "major": 8,
                "minor": 6,
                "revision": 0,
                "architecture": "x64",
                "modernui": 1,
            },
            "classnamespace": "box",
            "rect": [100.0, 100.0, 1500.0, 1100.0],
            "openrect": [0.0, 0.0, width, DEVICE_HEIGHT],
            "bglocked": 0,
            "openinpresentation": 1,
            "default_fontsize": 10.0,
            "default_fontface": 0,
            "default_fontname": "Arial Bold",
            "gridonopen": 1,
            "gridsize": [8.0, 8.0],
            "gridsnaponopen": 1,
            "objectsnaponopen": 0,
            "statusbarvisible": 2,
            "toolbarvisible": 1,
            "boxanimatetime": 500,
            "enablehscroll": 1,
            "enablevscroll": 1,
            "devicewidth": width,
            "description": "sus: chord progressions that play themselves",
            "digest": "",
            "tags": "",
            "style": "",
            "subpatcher_template": "",
            "boxes": p.boxes,
            "lines": p.lines,
            "dependency_cache": [
                {"name": "sus~.mxo", "type": "iLaX"},  # macOS
                {"name": "sus~.mxe64", "type": "iLaX"},  # Windows
                *({"name": f, "type": "TEXT"} for f in SCRIPTS),
            ],
            "latency": 0,
            "project": {
                "version": 1,
                "creationdate": 3590052493,
                "modificationdate": 3590052493,
                "viewrect": [0.0, 0.0, 300.0, 500.0],
                "autoorganize": 1,
                "hideprojectwindow": 1,
                "showdependencies": 1,
                "autolocalize": 0,
                "contents": {"patchers": {}},
                "layout": {},
                "searchpath": {},
                "detailsvisible": 0,
                "amxdtype": 1835887981,
                "readonly": 0,
                "devpathtype": 0,
                "devpath": ".",
                "sortmode": 0,
                "viewmode": 0,
            },
            "autosave": 0,
        }
    }


def pack(patcher: dict[str, Any]) -> bytes:
    body = json.dumps(patcher, indent="\t", ensure_ascii=False).encode() + b"\n\x00"
    return (
        b"ampf"
        + struct.pack("<I", 4)
        + b"mmmm"
        + b"meta"
        + struct.pack("<I", 4)
        + b"\x00\x00\x00\x00"
        + b"ptch"
        + struct.pack("<I", len(body))
        + body
    )


def unpack(data: bytes) -> dict[str, Any]:
    """The patcher JSON of an .amxd (tests, and inspecting Live's own devices)."""
    i = 0
    while i < len(data):
        tag = data[i : i + 4]
        (n,) = struct.unpack("<I", data[i + 4 : i + 8])
        if tag == b"ptch":
            result: dict[str, Any] = json.loads(data[i + 8 : i + 8 + n].rstrip(b"\x00"))
            return result
        i += 8 + n
    raise ValueError("no ptch chunk")


def main(argv: list[str] | None = None) -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out", type=Path)
    args = ap.parse_args(argv)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(pack(build_patcher()))
    for script in SCRIPTS:  # the device's scripts live next to it
        shutil.copyfile(Path(__file__).parent / "js" / script, args.out.parent / script)
    print(f"wrote {args.out}")


if __name__ == "__main__":
    main()
