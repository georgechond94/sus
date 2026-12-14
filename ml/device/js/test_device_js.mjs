// Node tests for the device's Max scripts (run by ml/device/test_js.py): each script runs in
// a sandbox with Max's globals (mgraphics, outlet, arrayfromargs, LiveAPI) mocked.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";

function load(file, extra = {}) {
  const out = [];
  const calls = [];
  const g = new Proxy(
    {},
    {
      get: (_, name) =>
        name === "text_measure"
          ? (s) => [String(s).length * 6, 10]
          : (...args) => calls.push([name, ...args]),
      set: () => true,
    },
  );
  const ctx = {
    mgraphics: g,
    outlet: (...args) => out.push(args.slice(1)),
    arrayfromargs: (args) => Array.from(args),
    Math,
    String,
    Number,
    ...extra,
  };
  vm.createContext(ctx);
  vm.runInContext(readFileSync(new URL(file, import.meta.url), "utf8"), ctx);
  return { ctx, out, calls };
}

test("strip: cards in two rows of eight; clicks audition, lock and pick alternatives", () => {
  const { ctx, out } = load("./sus_strip.js");
  ctx.strip("progression");
  ctx.cell(0, "Cmaj7", "Imaj7", 0);
  ctx.cell(9, "Dm9", "ii9", 1);
  ctx.alts(3, 1);
  const r0 = ctx.cardRect(0), r9 = ctx.cardRect(9), r7 = ctx.cardRect(7);
  assert.ok(Math.abs(r7[0] + r7[2] - 470) < 1e-6, "eight cards fill the width");
  assert.equal(r9[1], r0[1] + r0[3] + 3, "card 9 is on the second row");
  // A press on a card auditions it; the release ends it.
  ctx.onclick(r0[0] + 5, r0[1] + 5);
  ctx.ondrag(r0[0] + 5, r0[1] + 5, 0);
  // The lock corner toggles the lock (card 9 is locked: unlock it).
  ctx.onclick(r9[0] + r9[2] - 3, r9[1] + r9[3] - 3);
  // A dot picks that alternative; dots past the count do nothing.
  const d2 = ctx.dotCenter(2), d3 = ctx.dotCenter(3);
  ctx.onclick(d2[0], d2[1]);
  ctx.onclick(d3[0], d3[1]);
  // An empty card does nothing.
  const r5 = ctx.cardRect(5);
  ctx.onclick(r5[0] + 5, r5[1] + 5);
  assert.deepEqual(out, [
    ["audition", 0, 1],
    ["audition", 0, 0],
    ["lock", 9, 0],
    ["option", 2],
  ]);
});

test("strip: no locks outside progression modes, and headings say what the cards are", () => {
  const { ctx, out } = load("./sus_strip.js");
  ctx.cell(3, "E7", "V7/vi", 0);
  assert.equal(ctx.heading(), "");
  ctx.alts(2, 0);
  assert.equal(ctx.heading(), "alternatives");
  ctx.strip("follow");
  assert.match(ctx.heading(), /footswitch/);
  ctx.strip("anykey");
  assert.match(ctx.heading(), /each root/);
  const r = ctx.cardRect(3);
  ctx.onclick(r[0] + r[2] - 2, r[1] + r[3] - 2);  // the corner is just the card here
  assert.deepEqual(out, [["audition", 3, 1]]);
});

test("strip: paints every card, outlines locked ones, and survives empty text", () => {
  const { ctx, calls } = load("./sus_strip.js");
  ctx.cell(0, "A7(♭9,♭13)", "V7(♭9,♭13)/ii", 1);
  ctx.cell(1, undefined, undefined, 0);
  ctx.paint();
  const rounded = calls.filter((c) => c[0] === "rectangle_rounded").length;
  assert.equal(rounded, 16 + 1, "16 cards and one lock outline");
  const texts = calls.filter((c) => c[0] === "show_text").map((c) => c[1]);
  assert.ok(texts.includes("A7(♭9,♭13)"));
  // A long name is shrunk to fit its card.
  const sizes = calls.filter((c) => c[0] === "set_font_size").map((c) => c[1]);
  assert.ok(Math.min(...sizes) < 11);
});

test("keys: five octaves from C1, black keys between, zones and sounding notes coloured", () => {
  const { ctx } = load("./sus_keys.js");
  assert.equal(ctx.whiteCount(), 35);
  const c1 = ctx.keyRect(36), cs1 = ctx.keyRect(37), d1 = ctx.keyRect(38), b5 = ctx.keyRect(95);
  assert.equal(c1[0], 0);
  assert.ok(cs1[4] && cs1[0] > c1[0] && cs1[0] + cs1[2] < d1[0] + d1[2]);
  assert.ok(Math.abs(b5[0] + b5[2] - 470) < 1e-6);
  assert.equal(ctx.zone(40), "switch");
  assert.equal(ctx.zone(50), "bass");
  assert.equal(ctx.zone(64), "chord");
  const idle = ctx.colour(64);
  ctx.kb(64, 90);
  assert.notDeepEqual(ctx.colour(64), idle);
  ctx.kb(64, 0);
  assert.deepEqual(ctx.colour(64), idle);
  ctx.kb(64, 90);
  ctx.clear();
  assert.deepEqual(ctx.colour(64), idle);
  ctx.zones(0);
  assert.equal(ctx.zone(40), "chord");
});

// A small fake of Live's object model: objects by id, a few paths, and the calls used.
function fakeLive({ view = "Session", tracks, selectedTrack = 0, slot = [0, 0], deviceTrack = 99, songTime = 0, noArrangementClips = false }) {
  let next = 100;
  const objs = {};
  const add = (o) => {
    o.id = next++;
    objs[o.id] = o;
    return o;
  };
  const log = [];
  const ts = tracks.map((t) =>
    add({ kind: "track", midi: t.midi ?? 1, slots: [], arrangement: [] }),
  );
  tracks.forEach((t, k) => {
    for (const has of t.slots) {
      const sl = add({ kind: "slot", parent: ts[k].id, clip: 0 });
      if (has) sl.clip = add({ kind: "clip", notes: [] }).id;
      ts[k].slots.push(sl.id);
    }
  });
  const song = add({ kind: "song" });
  const paths = {
    "live_app view": add({ kind: "appview" }),
    live_set: song,
    "live_set view": add({ kind: "songview" }),
    "live_set view selected_track": ts[selectedTrack],
    "live_set view highlighted_clip_slot": objs[ts[slot[0]].slots[slot[1]]],
    "this_device canonical_parent": deviceTrack < ts.length ? ts[deviceTrack] : undefined,
  };
  const list = (xs) => xs.flatMap((x) => ["id", x]);
  function get(o, prop) {
    switch (o.kind + "." + prop) {
      case "appview.focused_document_view": return [view];
      case "song.signature_numerator": return [4];
      case "song.signature_denominator": return [4];
      case "song.current_song_time": return [songTime];
      case "track.has_midi_input": return [o.midi];
      case "track.clip_slots": return list(o.slots);
      case "track.arrangement_clips": return list(o.arrangement);
      case "slot.has_clip": return [o.clip ? 1 : 0];
      case "slot.clip": return ["id", o.clip];
      case "slot.canonical_parent": return ["id", o.parent];
      default: throw new Error("unexpected get " + o.kind + "." + prop);
    }
  }
  function LiveAPI(path) {
    const o = path.startsWith("id ") ? objs[Number(path.slice(3))] : paths[path];
    this.id = o ? String(o.id) : "0";
    this.get = (prop) => get(o, prop);
    this.set = (...args) => log.push(["set", o.kind, ...args]);
    this.call = (fn, ...args) => {
      log.push(["call", o.kind, fn, ...args]);
      if (fn === "create_clip") o.clip = add({ kind: "clip", notes: [], length: args[0] }).id;
      else if (fn === "create_midi_clip" && !noArrangementClips)
        o.arrangement.push(add({ kind: "clip", notes: [], start: args[0], length: args[1] }).id);
      else if (fn === "add_new_notes") o.notes = JSON.parse(JSON.stringify(args[0].notes));
    };
  }
  return { LiveAPI, objs, ts, log };
}

function writeClip(live) {
  const { ctx, out } = load("./sus_clip.js", { LiveAPI: live.LiveAPI });
  ctx.clip("begin", 16, "C", "Am", "F", "G");
  ctx.clip("note", 60, 0, 3.6, 100);
  ctx.clip("note", 64, 4, 3.6, 90);
  ctx.clip("end");
  assert.equal(out.length, 1);
  assert.equal(out[0][0], "notice");
  return out[0][1];
}

const clipsOf = (live) => Object.values(live.objs).filter((o) => o.kind === "clip" && o.notes.length);

test("clip (Session): fills the selected empty slot, names it and shows it", () => {
  const live = fakeLive({ tracks: [{ slots: [0, 0] }, { slots: [0, 0] }], slot: [1, 0] });
  const text = writeClip(live);
  assert.match(text, /wrote C Am F G to scene 1/);
  const [c] = clipsOf(live);
  assert.equal(live.objs[live.ts[1].slots[0]].clip, c.id);
  assert.equal(c.length, 16);
  assert.deepEqual(c.notes[1], { pitch: 64, start_time: 4, duration: 3.6, velocity: 90, mute: 0 });
  assert.ok(live.log.some((l) => l[0] === "set" && l[2] === "name" && l[3] === "C Am F G"));
  assert.ok(live.log.some((l) => l[2] === "detail_clip" && l[4] === c.id));
  assert.doesNotMatch(text, /own track/);
});

test("clip (Session): a taken slot moves down to the next empty one, never overwriting", () => {
  const live = fakeLive({ tracks: [{ slots: [1, 1, 0, 0] }], slot: [0, 0] });
  assert.match(writeClip(live), /scene 3/);
  const ids = live.ts[0].slots.map((id) => live.objs[id].clip);
  const [c] = clipsOf(live);
  assert.equal(ids[2], c.id);
  const full = fakeLive({ tracks: [{ slots: [0, 1, 1] }], slot: [0, 1] });
  assert.match(writeClip(full), /no empty clip slot/);
  assert.equal(full.log.filter((l) => l[0] === "call").length, 0);
});

test("clip (Session): refuses an audio track, and warns on chordgen's own track", () => {
  const audio = fakeLive({ tracks: [{ midi: 0, slots: [0] }], slot: [0, 0] });
  assert.match(writeClip(audio), /MIDI track/);
  assert.equal(audio.log.length, 0);
  const own = fakeLive({ tracks: [{ slots: [0] }], slot: [0, 0], deviceTrack: 0 });
  assert.match(writeClip(own), /own track/);
});

test("clip (Arrangement): on the selected MIDI track at the playhead's bar", () => {
  const live = fakeLive({ view: "Arranger", tracks: [{ slots: [] }, { slots: [] }], selectedTrack: 1, songTime: 21.5 });
  live.objs[999] = { id: 999, kind: "clip", notes: [], start: 0 };  // a clip already there
  live.ts[1].arrangement.push(999);
  assert.match(writeClip(live), /at bar 6/);
  assert.deepEqual(live.objs[999].notes, []);  // untouched
  const call = live.log.find((l) => l[2] === "create_midi_clip");
  assert.deepEqual(call.slice(3), [20, 16]);
  const [c] = clipsOf(live);
  assert.equal(c.start, 20);
  assert.equal(c.notes.length, 2);
  assert.ok(live.log.some((l) => l[2] === "detail_clip" && l[4] === c.id));
  const audio = fakeLive({ view: "Arranger", tracks: [{ midi: 0, slots: [] }] });
  assert.match(writeClip(audio), /MIDI track/);
  const old = fakeLive({ view: "Arranger", tracks: [{ slots: [] }], noArrangementClips: true });
  assert.match(writeClip(old), /try Session view/);
});
