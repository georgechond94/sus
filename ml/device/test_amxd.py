from __future__ import annotations

from pathlib import Path

import pytest

from ml.device.amxd import (
    DEVICE_HEIGHT,
    DEVICE_WIDTH,
    SCRIPTS,
    TABS,
    UNIMPLEMENTED,
    build_patcher,
    engine_params,
    pack,
    unpack,
)
from ml.engine import ENGINE

pytestmark = pytest.mark.skipif(ENGINE is None, reason="run `make py-engine` first")

MODEL_EXTRAS = {
    "model_note",
    "taste_info",
    "reset_taste",
    "favs_label",
    "favs_menu",
    "favs_remove",
}  # the Model tab's own boxes

LIVE_DEVICE = Path(
    "/Applications/Ableton Live 12 Suite.app/Contents/App-Resources/Misc/Max Devices/"
    "Max MIDI Effect.amxd"
)


def boxes() -> list[dict]:  # type: ignore[type-arg]
    return [b["box"] for b in build_patcher()["patcher"]["boxes"]]


def test_container_round_trips_and_matches_lives_layout() -> None:
    patcher = build_patcher()
    data = pack(patcher)
    assert data[:12] == b"ampf\x04\x00\x00\x00mmmm"
    assert data[12:24] == b"meta\x04\x00\x00\x00\x00\x00\x00\x00"
    assert data[24:28] == b"ptch"
    assert data.endswith(b"\n\x00")
    assert unpack(data) == patcher
    if LIVE_DEVICE.exists():  # same header as the MIDI effect template shipped with Live
        assert LIVE_DEVICE.read_bytes()[:24] == data[:24]


def test_every_implemented_parameter_is_a_live_parameter_with_its_stable_id() -> None:
    specs = {s["id"]: s for s in engine_params()}
    params = {b["varname"]: b for b in boxes() if b.get("parameter_enable") and "varname" in b}
    for pid, spec in specs.items():
        if pid in UNIMPLEMENTED:
            assert pid not in params
            continue
        box = params[pid]
        v = box["saved_attribute_attributes"]["valueof"]
        assert v["parameter_longname"] == spec["label"]
        assert v["parameter_initial"] == [spec["default"]]
        if spec["kind"] == "enum":
            assert v["parameter_enum"] == spec["options"].split("|")
        elif spec["kind"] in ("int", "continuous"):
            assert (v["parameter_mmin"], v["parameter_mmax"]) == (spec["min"], spec["max"])
    names = [
        b["saved_attribute_attributes"]["valueof"]["parameter_longname"]
        for b in boxes()
        if b.get("parameter_enable")
    ]
    assert len(names) == len(set(names))  # Live needs unique parameter names


def test_each_parameter_reaches_the_engine_as_param_id_value() -> None:
    patcher = build_patcher()["patcher"]
    by_id = {b["box"]["id"]: b["box"] for b in patcher["boxes"]}
    engine = next(i for i, b in by_id.items() if b.get("text") == "sus~")
    edges = [
        (ln["patchline"]["source"][0], ln["patchline"]["destination"][0]) for ln in patcher["lines"]
    ]
    for _, ids in TABS:
        for pid in ids:
            ctl = next(i for i, b in by_id.items() if b.get("varname") == pid)
            pre = [d for s, d in edges if s == ctl and by_id[d]["text"].startswith("prepend param")]
            assert len(pre) == 1
            assert by_id[pre[0]]["text"] == f"prepend param {pid}"
            assert (pre[0], engine) in edges


def test_state_pattr_is_a_hidden_blob_that_restores_the_engine() -> None:
    patcher = build_patcher()["patcher"]
    by_id = {b["box"]["id"]: b["box"] for b in patcher["boxes"]}
    pattr = next(i for i, b in by_id.items() if b.get("text", "").startswith("pattr"))
    v = by_id[pattr]["saved_attribute_attributes"]["valueof"]
    assert v["parameter_type"] == 3
    assert v["parameter_invisible"] == 1
    outs = [
        ln["patchline"]["destination"][0]
        for ln in patcher["lines"]
        if ln["patchline"]["source"][0] == pattr
    ]
    assert [by_id[o]["text"] for o in outs] == ["prepend restore"]


def test_keys_controllers_and_bend_from_live_reach_the_engine() -> None:
    patcher = build_patcher()["patcher"]
    by_id = {b["box"]["id"]: b["box"] for b in patcher["boxes"]}
    edges = {
        (
            by_id[ln["patchline"]["source"][0]].get("text"),
            ln["patchline"]["source"][1],
            by_id[ln["patchline"]["destination"][0]].get("text"),
        )
        for ln in patcher["lines"]
    }
    assert ("midiin", 0, "midiparse") in edges
    assert ("midiparse", 0, "prepend note") in edges  # outlet 0: pitch + velocity
    assert ("prepend note", 0, "sus~") in edges
    assert ("midiparse", 2, "prepend cc") in edges  # outlet 2: controller + value
    assert ("prepend cc", 0, "sus~") in edges
    assert ("midiparse", 5, "prepend bend") in edges  # outlet 5: pitch bend
    assert ("prepend bend", 0, "sus~") in edges


def wiring() -> tuple[dict[str, dict], list[tuple[str, int, str, int]]]:  # type: ignore[type-arg]
    patcher = build_patcher()["patcher"]
    by_id = {b["box"]["id"]: b["box"] for b in patcher["boxes"]}
    edges = [
        (
            ln["patchline"]["source"][0],
            ln["patchline"]["source"][1],
            ln["patchline"]["destination"][0],
            ln["patchline"]["destination"][1],
        )
        for ln in patcher["lines"]
    ]
    return by_id, edges


def route_out(by_id: dict, edges: list, selector: str) -> list[str]:  # type: ignore[type-arg]
    """Boxes fed by the engine's info route outlet for `selector`."""
    engine = next(i for i, b in by_id.items() if b.get("text") == "sus~")
    route = next(d for s, o, d, _ in edges if s == engine and o == 1)
    words = by_id[route]["text"].split()[1:]
    return [d for s, o, d, _ in edges if s == route and o == words.index(selector)]


def test_parameters_the_engine_changes_are_set_on_their_controls_without_output() -> None:
    by_id, edges = wiring()
    (echo,) = route_out(by_id, edges, "paramout")
    ids = by_id[echo]["text"].split()[1:]
    placed = [pid for _, group in TABS for pid in group]
    assert sorted(ids) == sorted(placed)
    assert "latch" in ids  # key switch G1
    for k, pid in enumerate(ids):
        (setter,) = [d for s, o, d, _ in edges if s == echo and o == k]
        assert by_id[setter]["text"] == "prepend set"
        (ctl,) = [d for s, _, d, _ in edges if s == setter]
        assert by_id[ctl]["varname"] == pid


def fed_by(by_id: dict, edges: list, src: str, outlet: int | None = None) -> list[str]:  # type: ignore[type-arg]
    return [str(d) for s, o, d, _ in edges if s == src and (outlet is None or o == outlet)]


def named(by_id: dict, varname: str) -> str:  # type: ignore[type-arg]
    return str(next(i for i, b in by_id.items() if b.get("varname") == varname))


def test_every_parameter_sits_in_exactly_one_tab_and_only_the_first_shows_at_first() -> None:
    placed = [pid for _, ids in TABS for pid in ids]
    assert len(placed) == len(set(placed))
    assert set(placed) == {s["id"] for s in engine_params()} - UNIMPLEMENTED
    by_id, _ = wiring()
    for t, (_, ids) in enumerate(TABS):
        for pid in ids:
            for name in (pid, f"label_{pid}"):
                assert bool(by_id[named(by_id, name)].get("hidden")) == (t != 0), name


def test_choosing_a_tab_shows_its_controls_and_hides_every_other_tabs() -> None:
    by_id, edges = wiring()
    tab = named(by_id, "tabs")
    v = by_id[tab]["saved_attribute_attributes"]["valueof"]
    assert v["parameter_enum"] == [t for t, _ in TABS]
    assert v["parameter_invisible"] == 2  # saved with the set, not automated
    (pick,) = fed_by(by_id, edges, tab, 0)
    assert by_id[pick]["text"] == "sel " + " ".join(str(k) for k in range(len(TABS)))
    every = {n for _, ids in TABS for pid in ids for n in (pid, f"label_{pid}")} | MODEL_EXTRAS
    for k, (title, ids) in enumerate(TABS):
        (msg,) = fed_by(by_id, edges, pick, k)
        (tp,) = fed_by(by_id, edges, msg)
        assert by_id[tp]["text"] == "thispatcher"
        parts = [part.split() for part in by_id[msg]["text"].split(", ")]
        shown = {n for verb, what, n in parts if (verb, what) == ("script", "show")}
        hidden = {n for verb, what, n in parts if (verb, what) == ("script", "hide")}
        mine = {n for pid in ids for n in (pid, f"label_{pid}")}
        if title == "Model":
            mine |= MODEL_EXTRAS
        assert shown == mine, title
        assert hidden == every - mine, title
        for name in every:  # every name in the message is a real box
            named(by_id, name)


def test_each_button_sends_its_command_once_per_click() -> None:
    by_id, edges = wiring()
    engine = next(i for i, b in by_id.items() if b.get("text") == "sus~")
    expect = {
        "generate": "generate",
        "reroll": "reroll",
        "undo": "undo",
        "redo": "redo",
        "like": "rate 1",
        "nah": "rate -1",
        "keep": "rate 2",
        "toclip": "clip",
        "tomid": "midifile",
        "reset_taste": "resettaste",
    }
    for name, cmd in expect.items():
        btn = named(by_id, name)
        assert by_id[btn]["mode"] == 0  # momentary
        (filt,) = fed_by(by_id, edges, btn, 0)
        assert by_id[filt]["text"] == "route bang 1 0"
        msgs = set(fed_by(by_id, edges, filt, 0)) | set(fed_by(by_id, edges, filt, 1))
        assert fed_by(by_id, edges, filt, 2) == []  # the release (0) sends nothing
        (msg,) = msgs
        assert by_id[msg]["text"] == cmd
        assert fed_by(by_id, edges, msg) == [engine]
    # Generate and Re-roll stay Live parameters with their names (MIDI-mappable).
    for name, longname in (("generate", "Generate"), ("reroll", "Re-roll")):
        box = by_id[named(by_id, name)]
        assert box["parameter_enable"] == 1
        assert box["saved_attribute_attributes"]["valueof"]["parameter_longname"] == longname


def test_undo_and_redo_grey_out_when_there_is_nothing_to_step_to() -> None:
    by_id, edges = wiring()
    (unpack_box,) = route_out(by_id, edges, "history")
    assert by_id[unpack_box]["text"] == "unpack 0 0"
    for k, name in enumerate(("undo", "redo")):
        (act,) = fed_by(by_id, edges, unpack_box, k)
        assert by_id[act]["text"] == "active $1"
        assert fed_by(by_id, edges, act) == [named(by_id, name)]


def test_the_strip_keyboard_and_clip_writer_are_wired_to_the_engine() -> None:
    by_id, edges = wiring()
    engine = next(i for i, b in by_id.items() if b.get("text") == "sus~")
    route = fed_by(by_id, edges, engine, 1)[0]
    words = by_id[route]["text"].split()[1:]
    strip = next(i for i, b in by_id.items() if b.get("filename") == "sus_strip.js")
    keys = next(i for i, b in by_id.items() if b.get("filename") == "sus_keys.js")
    writer = next(i for i, b in by_id.items() if b.get("filename") == "sus_clip.js")
    assert by_id[strip]["maxclass"] == by_id[keys]["maxclass"] == "jsui"
    assert by_id[writer]["text"] == "js sus_clip.js"
    # cell / lit / strip / alts are not routed: they reach the strip with their selector.
    for sel in ("cell", "lit", "strip", "alts"):
        assert sel not in words
    assert fed_by(by_id, edges, route, len(words)) == [strip]
    assert fed_by(by_id, edges, strip) == [engine]  # audition, lock, option
    (kb,) = route_out(by_id, edges, "kb")
    assert by_id[kb]["text"] == "prepend kb"
    assert fed_by(by_id, edges, kb) == [keys]
    (zones,) = [
        d
        for d in fed_by(by_id, edges, named(by_id, "key_zones"), 0)
        if by_id[d]["text"] == "prepend zones"
    ]
    assert fed_by(by_id, edges, zones) == [keys]
    (clip,) = route_out(by_id, edges, "clip")
    assert by_id[clip]["text"] == "prepend clip"
    assert fed_by(by_id, edges, clip) == [writer]
    assert fed_by(by_id, edges, writer) == [route]  # its notices reach the status line
    (status_set,) = route_out(by_id, edges, "status")
    assert route_out(by_id, edges, "notice") == [status_set]
    roman = named(by_id, "roman_first")
    (rm,) = fed_by(by_id, edges, roman, 0)
    assert by_id[rm]["text"] == "prepend roman"
    assert fed_by(by_id, edges, rm) == [engine]


def test_the_scripts_ship_next_to_the_device() -> None:
    js = Path(__file__).parent / "js"
    deps = {d["name"] for d in build_patcher()["patcher"]["dependency_cache"]}
    for script in SCRIPTS:
        assert (js / script).is_file()
        assert script in deps
    assert {"sus~.mxo", "sus~.mxe64"} <= deps  # the external, on either platform


def test_the_panel_fits_the_device_and_nothing_visible_overlaps() -> None:
    patcher = build_patcher()["patcher"]
    assert patcher["devicewidth"] == DEVICE_WIDTH
    shown = []
    for b in boxes():
        if not b.get("presentation"):
            continue
        x, y, w, h = b["presentation_rect"]
        assert x >= 0, b
        assert y >= 0, b
        assert x + w <= DEVICE_WIDTH, b
        assert y + h <= DEVICE_HEIGHT, b
        shown.append((b.get("varname", b["id"]), (x, y, w, h)))
    members = {
        title: {n for pid in ids for n in (pid, f"label_{pid}")}
        | (MODEL_EXTRAS if title == "Model" else set())
        for title, ids in TABS
    }
    in_a_tab = set().union(*members.values())
    # Per tab: the boxes outside the tabs plus that tab's; none may overlap another.
    for title, mine in members.items():
        rects = [(n, r) for n, r in shown if n not in in_a_tab or n in mine]
        for i, (a, ra) in enumerate(rects):
            for b2, rb in rects[i + 1 :]:
                overlap = (
                    ra[0] < rb[0] + rb[2]
                    and rb[0] < ra[0] + ra[2]
                    and ra[1] < rb[1] + rb[3]
                    and rb[1] < ra[1] + ra[3]
                )
                assert not overlap, (title, a, b2)


# Box classes Max builds from a patcher file. A "js" object is a newobj box ("js <file>"): a box
# with maxclass "js" is not created, and Max deletes its patch cords (the → Clip bug).
MAX_CLASSES = {
    "newobj",
    "message",
    "jsui",
    "live.text",
    "live.comment",
    "live.menu",
    "live.numbox",
    "live.toggle",
    "live.tab",
    "umenu",
}


def test_every_box_is_a_class_max_can_build() -> None:
    for b in boxes():
        assert b["maxclass"] in MAX_CLASSES, b
        if b["maxclass"] == "newobj":
            assert b["text"].strip(), b
    scripts = [b for b in boxes() if str(b.get("text", "")).startswith("js ")]
    assert [b["maxclass"] for b in scripts] == ["newobj"]


def test_engine_messages_no_panel_object_shows_stop_at_the_route() -> None:
    from ml.device.amxd import ROUTE_UNUSED, ROUTE_USED

    by_id, edges = wiring()
    engine = next(i for i, b in by_id.items() if b.get("text") == "sus~")
    (route,) = fed_by(by_id, edges, engine, 1)
    assert by_id[route]["text"].split()[1:] == ROUTE_USED + ROUTE_UNUSED
    assert by_id[route]["numoutlets"] == len(ROUTE_USED + ROUTE_UNUSED) + 1
    for k in range(len(ROUTE_USED), len(ROUTE_USED + ROUTE_UNUSED)):
        assert fed_by(by_id, edges, route, k) == []
    # Every message the external sends is either routed or meant for the strip.
    src = (Path(__file__).parents[2] / "engine-cpp/max/chordgen_tilde.cpp").read_text()
    import re

    sent = set(re.findall(r'outlet_anything\(x->info_out, gensym\("(\w+)"\)', src))
    assert sent - set(ROUTE_USED + ROUTE_UNUSED) == {"cell", "lit", "strip", "alts"}


def test_every_patch_cord_fits_its_boxes() -> None:
    by_id, edges = wiring()
    for s, o, d, i in edges:
        assert o < by_id[s]["numoutlets"], (by_id[s], o)
        assert i < by_id[d]["numinlets"], (by_id[d], i)


def test_the_model_tab_shows_the_users_taste() -> None:
    by_id, edges = wiring()
    (msg,) = route_out(by_id, edges, "taste")
    assert by_id[msg]["text"] == "prepend set"  # the engine writes the whole line
    assert fed_by(by_id, edges, msg) == [named(by_id, "taste_info")]
    model = next(ids for title, ids in TABS if title == "Model")
    del model
    for name in MODEL_EXTRAS:
        assert by_id[named(by_id, name)].get("hidden") == 1  # Model is not the first tab


def test_favourites_menu_recalls_and_removes_the_one_chosen() -> None:
    by_id, edges = wiring()
    engine = next(i for i, b in by_id.items() if b.get("text") == "sus~")
    menu = named(by_id, "favs_menu")
    (favs_in,) = route_out(by_id, edges, "favs")
    assert by_id[favs_in]["text"] == "route clear"
    assert menu in fed_by(by_id, edges, favs_in, 1)  # "append <name>" reaches the menu
    (cleared,) = fed_by(by_id, edges, favs_in, 0)
    (clear_msg,) = fed_by(by_id, edges, cleared, 0)
    assert by_id[clear_msg]["text"] == "clear"
    assert fed_by(by_id, edges, clear_msg) == [menu]
    # Choosing an item recalls it and remembers it for Remove.
    outs = fed_by(by_id, edges, menu, 0)
    recall = next(d for d in outs if by_id[d]["text"] == "prepend favourite")
    assert fed_by(by_id, edges, recall) == [engine]
    chosen = next(d for d in outs if by_id[d]["text"] == "int -1")
    assert (menu, 0, chosen, 1) in edges  # stored, not sent
    # A rebuilt menu forgets the choice, so Remove can't hit the wrong one.
    (forget,) = fed_by(by_id, edges, cleared, 1)
    assert by_id[forget]["text"] == "-1"
    assert (forget, 0, chosen, 1) in edges
    (filt,) = fed_by(by_id, edges, named(by_id, "favs_remove"), 0)
    assert set(fed_by(by_id, edges, filt, 0)) == {chosen}
    assert fed_by(by_id, edges, filt, 2) == []
    (unfav,) = fed_by(by_id, edges, chosen, 0)
    assert by_id[unfav]["text"] == "prepend unfavourite"
    assert fed_by(by_id, edges, unfav) == [engine]


def test_live_tempo_reaches_the_engine_from_the_live_api() -> None:
    by_id, edges = wiring()
    engine = next(i for i, b in by_id.items() if b.get("text") == "sus~")
    thisdevice = next(i for i, b in by_id.items() if b.get("text") == "live.thisdevice")
    observer = next(i for i, b in by_id.items() if b.get("text") == "live.observer")
    (tempo_msg,) = fed_by(by_id, edges, observer, 0)
    assert by_id[tempo_msg]["text"] == "prepend tempo"
    assert fed_by(by_id, edges, tempo_msg) == [engine]
    # live_set's id into the observer's right inlet; "property tempo" into its left.
    live_path = next(i for i, b in by_id.items() if b.get("text") == "live.path")
    assert (live_path, 0, observer, 1) in edges
    path_msgs = [s for s, _, d, _ in edges if d == live_path]
    assert [by_id[m]["text"] for m in path_msgs] == ["path live_set"]
    prop = [s for s, _, d, inlet in edges if d == observer and inlet == 0]
    assert [by_id[m]["text"] for m in prop] == ["property tempo"]
    # Both are sent when the device is ready, the path first (a trigger fires right to left).
    (trig,) = [d for d in fed_by(by_id, edges, thisdevice, 0) if by_id[d]["text"] == "t b b"]
    assert (trig, 1, path_msgs[0], 0) in edges
    assert (trig, 0, prop[0], 0) in edges
