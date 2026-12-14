"""Manual check of the external in standalone Max (ADR 0016).

Writes a patch that loads sus~, starts DSP and the transport, and writes what the
external reported (status, cells, state, probe, MIDI byte count) to a text file:
    python3 engine-cpp/max/smoke.py <out.maxpat> <result.txt>
"""

import json
import sys

out, result = sys.argv[1], sys.argv[2]
boxes, lines = [], []


def box(text, outs=1, ins=1, cls="newobj"):
    i = f"obj-{len(boxes) + 1}"
    x, y = 20 + 160 * (len(boxes) % 5), 20 + 40 * (len(boxes) // 5)
    boxes.append(
        {
            "box": {
                "id": i,
                "maxclass": cls,
                "text": text,
                "numinlets": ins,
                "numoutlets": outs,
                "outlettype": [""] * outs,
                "patching_rect": [x, y, 150, 22],
            }
        }
    )
    return i


def wire(a, o, b, i=0):
    lines.append({"patchline": {"source": [a, o], "destination": [b, i]}})


lb = box("loadbang")
d1 = box("delay 500")
start = box("; dsp start", 0, 2, "message")
wire(lb, 0, d1)
wire(d1, 0, start)
eng = box("sus~", 2)
init = box("init", 1, 2, "message")
wire(d1, 0, init)
wire(init, 0, eng)
d2 = box("delay 4000")
wire(lb, 0, d2)
tr = box("transport", 9, 2)
one = box("1", 1, 2, "message")
wire(d2, 0, one)
wire(one, 0, tr)
coll = box("coll smoke", 4)
cnt = box("counter", 4, 3)
wire(eng, 0, cnt)
pb = box("prepend store bytes", 1)
wire(cnt, 0, pb)
wire(pb, 0, coll)
# Live's tempo as the device's live.observer would send it (ADR 0032): the readout must say 87.
dt = box("delay 1000")
wire(lb, 0, dt)
tm = box("tempo 87.", 1, 2, "message")
wire(dt, 0, tm)
wire(tm, 0, eng)
rt = box("route status state cell probe transport", 6)
wire(eng, 1, rt)
ps = box("prepend store status", 1)
wire(rt, 0, ps)
wire(ps, 0, coll)
pst = box("prepend store state", 1)
wire(rt, 1, pst)
wire(pst, 0, coll)
pc = box("prepend store cell", 1)
wire(rt, 2, pc)
wire(pc, 0, coll)
# A slot key with the transport stopped (DSP asked at 0.5 s, transport at 4 s): its chord
# should sound at once; the byte count just before the transport starts shows it.
dk = box("delay 2500")
wire(lb, 0, dk)
key = box("note 61 100", 1, 2, "message")
wire(dk, 0, key)
wire(key, 0, eng)
held = box("int", 1, 2)
wire(cnt, 0, held, 1)
de = box("delay 3500")
wire(lb, 0, de)
wire(de, 0, held)
pe = box("prepend store early", 1)
wire(held, 0, pe)
wire(pe, 0, coll)
d4 = box("delay 7500")
wire(lb, 0, d4)
pr = box("probe", 1, 2, "message")
wire(d4, 0, pr)
wire(pr, 0, eng)
pp = box("prepend store probe", 1)
d3 = box("delay 8000")
wire(lb, 0, d3)
wire(rt, 3, pp)
wire(pp, 0, coll)
ptr = box("prepend store transport", 1)
wire(rt, 4, ptr)
wire(ptr, 0, coll)
w = box(f"write {result}", 1, 2, "message")
wire(d3, 0, w)
wire(w, 0, coll)
patcher = {
    "fileversion": 1,
    "appversion": {"major": 9, "minor": 0, "revision": 7, "architecture": "x64", "modernui": 1},
    "classnamespace": "box",
    "rect": [50, 50, 900, 400],
    "boxes": boxes,
    "lines": lines,
}
with open(out, "w") as f:
    json.dump({"patcher": patcher}, f, indent=1)
