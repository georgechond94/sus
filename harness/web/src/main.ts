import "./style.css";
import { api, type BassChoice, type ChordOverride, type Pack, type Progression, type Settings } from "./api";
import { builtInSynth, midiOutputs, Player, type Output } from "./player";

const KEYS = ["C", "D♭", "D", "E♭", "E", "F", "F♯", "G", "A♭", "A", "B♭", "B"];
const MODES = ["major", "minor", "dorian", "mixolydian"];
const STYLES = ["pop", "rock", "folk", "jazz", "blues", "soulrnb", "gospel", "latin", "electronic", "cinematic", "other"];

const player = new Player();
let outputs: Output[] = [];
let systems: string[] = [];
let voicingStyles: string[] = ["auto"];
let patterns: string[] = ["sustain"];
const BASS_MODES = ["root", "alternate", "walking", "pedal", "off"];
let current: Progression | null = null;
let locks: boolean[] = [];
// Per-chord voicing overrides (bass tone, inversion shift), kept across re-voicing.
let overrides: ChordOverride[] = [];
const BASS_CHOICES: BassChoice[] = ["auto", "root", "third", "fifth", "seventh"];
const BASS_LABEL: Record<BassChoice, string> = { auto: "bass: auto", root: "bass: root", third: "bass: 3rd", fifth: "bass: 5th", seventh: "bass: 7th" };
let ab: { pair: string; a: Progression; b: Progression; revealed: string | null } | null = null;
let pack: { data: Pack; index: number } | null = null;
let tab: "explore" | "ab" | "pack" = "explore";

const app = document.querySelector<HTMLDivElement>("#app")!;

function h<K extends keyof HTMLElementTagNameMap>(
  tag: K,
  attrs: Record<string, string | boolean | number> = {},
  ...children: (Node | string | null)[]
): HTMLElementTagNameMap[K] {
  const el = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k.startsWith("on") && typeof v !== "string") continue;
    if (typeof v === "boolean") {
      if (v) el.setAttribute(k, "");
    } else el.setAttribute(k, String(v));
  }
  for (const c of children) if (c !== null) el.append(c);
  return el;
}

function select(id: string, options: [string, string][], value: string): HTMLSelectElement {
  const s = h("select", { id });
  for (const [v, label] of options) s.append(h("option", { value: v, ...(v === value ? { selected: true } : {}) }, label));
  return s;
}

function val(id: string): string {
  return (document.getElementById(id) as HTMLInputElement | HTMLSelectElement).value;
}

function settings(): Settings {
  const style = val("style");
  const cplx = val("cplx");
  return {
    length: Number(val("length")),
    style: style === "auto" ? null : style,
    complexity: cplx === "auto" ? null : Number(cplx),
    mode: val("mode"),
    loop: (document.getElementById("loop") as HTMLInputElement).checked,
    surprise: Number(val("surprise")) / 100,
    tonic: Number(val("key")),
    voicing: val("voicing"),
    voices: Number(val("voices")),
    smoothness: Number(val("smoothness")) / 100,
    root_position: (document.getElementById("rootpos") as HTMLInputElement).checked,
    bass_inversions: Number(val("bassinv")) / 100,
    overrides: overrides.some((o) => o.bass !== "auto" || o.shift !== 0) ? overrides : null,
    pattern: val("pattern"),
    swing: Number(val("swing")) / 100,
    syncopation: Number(val("syncopation")) / 100,
    feel: val("feel"),
    feel_amount: Number(val("feelamt")) / 100,
    humanize_ms: Number(val("humanize")),
    strum_ms: Number(val("strum")),
    bass_mode: val("bassmode"),
    harmonic_rhythm: val("hrhy") as "natural" | "even",
    bars: Number(val("bars")),
    pace: val("pace") as "slow" | "medium" | "fast",
    variation: Number(val("variation")) / 100,
    bpm: player.bpm,
  };
}

function status(msg: string, error = false): void {
  const el = document.getElementById("status")!;
  el.textContent = msg;
  el.className = error ? "status error" : "status";
}

async function run<T>(f: () => Promise<T>): Promise<T | undefined> {
  try {
    return await f();
  } catch (e) {
    status(String(e), true);
    return undefined;
  }
}

function strip(p: Progression, opts: { locks?: boolean; label?: string } = {}): HTMLElement {
  const wrap = h("div", { class: "strip" });
  if (opts.label) wrap.append(h("div", { class: "strip-label" }, opts.label));
  p.chords.forEach((c, i) => {
    const card = h(
      "button",
      { class: `card${opts.locks && locks[i] ? " locked" : ""}`, "data-index": i, title: "Click to audition" },
      h("span", { class: "sym" }, c.symbol),
      h("span", { class: "roman" }, c.roman),
      h("span", { class: "dur" }, beatsText(c.duration)),
    );
    card.addEventListener("click", () => player.audition(c));
    if (opts.locks) {
      const ov = overrides[i] ?? { bass: "auto", shift: 0 };
      const tools = h("span", { class: "voicing-tools" });
      const bass = h("span", { class: `tool${ov.bass !== "auto" ? " on" : ""}`, title: "Bass note of this chord (click to cycle)" }, BASS_LABEL[ov.bass]);
      bass.addEventListener("click", (ev) => {
        ev.stopPropagation();
        const next = BASS_CHOICES[(BASS_CHOICES.indexOf(ov.bass) + 1) % BASS_CHOICES.length] ?? "auto";
        setOverride(i, { ...ov, bass: next });
      });
      const down = h("span", { class: "tool", title: "Inversion down" }, "▼");
      const up = h("span", { class: "tool", title: "Inversion up" }, "▲");
      const shift = h("span", { class: `tool shift${ov.shift ? " on" : ""}`, title: "Inversion shift (click to reset)" }, ov.shift > 0 ? `+${ov.shift}` : String(ov.shift));
      down.addEventListener("click", (ev) => {
        ev.stopPropagation();
        setOverride(i, { ...ov, shift: Math.max(-4, ov.shift - 1) });
      });
      up.addEventListener("click", (ev) => {
        ev.stopPropagation();
        setOverride(i, { ...ov, shift: Math.min(4, ov.shift + 1) });
      });
      shift.addEventListener("click", (ev) => {
        ev.stopPropagation();
        setOverride(i, { ...ov, shift: 0 });
      });
      tools.append(bass, down, shift, up);
      card.append(tools);
      if (c.chord.duration) {
        const lenTools = h("span", { class: "voicing-tools" });
        const shorter = h("span", { class: "tool", title: "One beat shorter" }, "−");
        const longer = h("span", { class: "tool", title: "One beat longer" }, "+");
        shorter.addEventListener("click", (ev) => {
          ev.stopPropagation();
          setLength(i, -4);
        });
        longer.addEventListener("click", (ev) => {
          ev.stopPropagation();
          setLength(i, 4);
        });
        lenTools.append(h("span", { class: "muted" }, "length"), shorter, longer);
        card.append(lenTools);
      }
      const lock = h("span", { class: "lock", title: "Lock this chord" }, locks[i] ? "🔒" : "🔓");
      lock.addEventListener("click", (ev) => {
        ev.stopPropagation();
        locks[i] = !locks[i];
        render();
      });
      card.append(lock);
    }
    wrap.append(card);
  });
  return wrap;
}

function beatsText(sixteenths: number): string {
  const beats = sixteenths / 4;
  const txt = Number.isInteger(beats) ? String(beats) : beats.toFixed(1);
  return `${txt} beat${beats === 1 ? "" : "s"}`;
}

// Change one chord's length (in 16ths) and re-render; the progression may then end off the
// bar line, which is the user's call.
function setLength(i: number, delta: number): void {
  if (!current) return;
  const c = current.chords[i];
  if (!c || !c.chord.duration) return;
  const next = Math.min(64, Math.max(4, c.chord.duration + delta));
  if (next === c.chord.duration) return;
  c.chord = { ...c.chord, duration: next };
  void revoice();
}

function setOverride(i: number, ov: ChordOverride): void {
  if (!current) return;
  while (overrides.length < current.chords.length) overrides.push({ bass: "auto", shift: 0 });
  overrides[i] = ov;
  void revoice();
}

// Re-voice the current progression with the current voicing/rhythm settings (chords kept).
async function revoice(): Promise<void> {
  if (!current) return;
  const p = await run(() =>
    api.render({ system: current!.system ?? "markov", settings: settings(), seed: current!.seed, chords: current!.chords.map((c) => c.chord) }),
  );
  if (!p) return;
  current = p;
  render();
  if (player.playing) playProgression(p);
}

function rating(p: Progression, packName?: string, item?: number): HTMLElement {
  const box = h("div", { class: "rating" }, h("span", { class: "muted" }, "Rate: "));
  const word = h("input", { type: "text", placeholder: "one word (keeper, cheesy, lost…)", maxlength: 40 });
  for (let r = 1; r <= 5; r++) {
    const b = h("button", { class: "star" }, String(r));
    b.addEventListener("click", async () => {
      await run(() => api.rate(p, r, word.value, packName, item));
      status(`Rated ${r}${word.value ? ` (“${word.value}”)` : ""} — logged to ratings.jsonl`);
      if (pack && packName) {
        pack.index = Math.min(pack.index + 1, pack.data.items.length);
        render();
      }
    });
    box.append(b);
  }
  box.append(word);
  return box;
}

function controls(): HTMLElement {
  const sys = select("system", systems.map((s) => [s, s]), systems.includes("transformer") ? "transformer" : systems[0] ?? "markov");
  return h(
    "div",
    { class: "controls" },
    h("label", {}, "System", sys),
    h("label", {}, "Key", select("key", KEYS.map((k, i) => [String(i), k]), "0")),
    h("label", {}, "Mode", select("mode", MODES.map((m) => [m, m]), "major")),
    h("label", {}, "Style", select("style", [["auto", "auto"], ...STYLES.map((s): [string, string] => [s, s])], "auto")),
    h("label", {}, "Complexity", select("cplx", [["auto", "auto"], ...[1, 2, 3, 4, 5].map((c): [string, string] => [String(c), String(c)])], "auto")),
    h("label", {}, "Chords", h("input", { id: "length", type: "number", min: 1, max: 16, value: 4 })),
    h("label", {}, "Surprise", h("input", { id: "surprise", type: "range", min: 0, max: 100, value: 0 })),
    h("label", { class: "check" }, h("input", { id: "loop", type: "checkbox" }), "Loop"),
    h("label", {}, "Voicing", select("voicing", voicingStyles.map((v) => [v, v.replace("_", " ")]), "auto")),
    h("label", {}, "Voices", h("input", { id: "voices", type: "number", min: 3, max: 6, value: 4 })),
    h("label", { title: "How strongly voices move to the nearest notes (inversions) between chords" }, "Voice leading", h("input", { id: "smoothness", type: "range", min: 0, max: 200, value: 100 })),
    h("label", { title: "Let the bass take the 3rd, 5th or 7th for a smoother bass line (C  G/B  Am)" }, "Bass inversions", h("input", { id: "bassinv", type: "range", min: 0, max: 100, value: 50 })),
    h("label", { class: "check", title: "Upper voices always in root position" }, h("input", { id: "rootpos", type: "checkbox" }), "Root position"),
    h("label", {}, "Seed", h("input", { id: "seed", type: "number", placeholder: "random" })),
    h("div", { class: "break" }),
    h("label", { title: "Natural: chord lengths from the model (or from real songs for Markov). Even: all the same." }, "Harmonic rhythm", select("hrhy", [["natural", "natural"], ["even", "even"]], "natural")),
    h("label", { title: "Total length in bars of 4/4. Auto: chosen to match the pace." }, "Bars", select("bars", [["0", "auto"], ...[1, 2, 3, 4, 6, 8, 12, 16].map((b): [string, string] => [String(b), String(b)])], "0")),
    h("label", { title: "How often chords change when Bars is auto" }, "Pace", select("pace", [["slow", "slow"], ["medium", "medium"], ["fast", "fast"]], "medium")),
    h("div", { class: "break" }),
    h("label", {}, "Pattern", select("pattern", patterns.map((p) => [p, p.replace(/_/g, " ")]), "sustain")),
    h("label", {}, "Swing %", h("input", { id: "swing", type: "range", min: 50, max: 75, value: 50 })),
    h("label", { title: "How often a chord change comes early (an 8th, sometimes a 16th). Repeats every loop; Variation lets passes differ." }, "Push", h("input", { id: "syncopation", type: "range", min: 0, max: 100, value: 17 })),
    h("label", { title: "Groove: the same small timing and velocity shape on every pass. Straight = on the grid." }, "Feel",
      select("feel", [["straight", "straight"], ["laid_back", "laid back"], ["on_top", "on top"], ["pocket", "pocket"]], "laid_back")),
    h("label", {}, "Feel amount", h("input", { id: "feelamt", type: "range", min: 0, max: 200, value: 100 })),
    h("label", { title: "Random timing on top of the feel, different every pass." }, "Humanise ms", h("input", { id: "humanize", type: "range", min: 0, max: 25, value: 0 })),
    h("label", {}, "Strum ms", h("input", { id: "strum", type: "range", min: 0, max: 120, value: 0 })),
    h("label", {}, "Bass", select("bassmode", BASS_MODES.map((b) => [b, b]), "root")),
    h("label", {}, "Variation", h("input", { id: "variation", type: "range", min: 0, max: 100, value: 0 })),
  );
}

function playProgression(p: Progression, loop = true): void {
  if (p.events && p.loop_ppq) player.playEvents(p.events, p.loop_ppq, p.chords, loop);
  else player.play(p.chords, loop);
}

async function generate(reroll: boolean): Promise<void> {
  const seedText = val("seed");
  const body = {
    system: val("system"),
    settings: settings(),
    seed: seedText === "" ? null : Number(seedText),
    ...(reroll && current ? { chords: current.chords.map((c) => c.chord), locked: locks } : {}),
  };
  const p = await run(() => api.generate(body));
  if (!p) return;
  if (!reroll || !current || locks.length !== p.chords.length) {
    locks = p.chords.map(() => false);
    overrides = p.chords.map(() => ({ bass: "auto", shift: 0 }));
  } else {
    overrides = overrides.map((o, i) => (locks[i] ? o : { bass: "auto", shift: 0 }));  // keep on locked chords
  }
  current = p;
  status(`${p.system} ${p.model_version} · seed ${p.seed}`);
  render();
  playProgression(p);
}

function exploreView(): HTMLElement {
  const view = h("section", {});
  const gen = h("button", { class: "primary" }, "Generate");
  gen.addEventListener("click", () => void generate(false));
  const re = h("button", {}, "Re-roll unlocked");
  re.addEventListener("click", () => void generate(true));
  const play = h("button", {}, player.playing ? "Stop" : "Play");
  play.addEventListener("click", () => {
    if (player.playing) player.stop();
    else if (current) playProgression(current);
    render();
  });
  const dl = h("button", {}, "Download .mid");
  dl.addEventListener("click", async () => {
    if (!current) return;
    const blob = await api.midi(current);
    const a = h("a", { href: URL.createObjectURL(blob), download: `chordgen-${current.seed}.mid` });
    a.click();
  });
  view.append(controls(), h("div", { class: "row" }, gen, re, play, dl));
  if (current) view.append(strip(current, { locks: true }), rating(current));
  else view.append(h("p", { class: "muted" }, "Press Generate (or the space bar)."));
  return view;
}

function abView(): HTMLElement {
  const view = h("section", {});
  const go = h("button", { class: "primary" }, "New blind pair");
  go.addEventListener("click", async () => {
    const r = await run(() => api.ab(settings(), ["transformer", "markov"]));
    if (!r) return;
    ab = { pair: r.pair_id, a: r.a, b: r.b, revealed: null };
    render();
  });
  view.append(controls(), h("p", { class: "muted" }, "Same settings and seed, two systems, random order. Pick the one you would keep."), h("div", { class: "row" }, go));
  if (ab) {
    const pair = ab;
    for (const side of ["a", "b"] as const) {
      const p = pair[side];
      const play = h("button", {}, `Play ${side.toUpperCase()}`);
      play.addEventListener("click", () => playProgression(p));
      view.append(h("div", { class: "row" }, play), strip(p, { label: side.toUpperCase() }));
    }
    const choices = h("div", { class: "row" });
    for (const c of ["a", "b", "same"] as const) {
      const b = h("button", { class: c === "same" ? "" : "primary" }, c === "same" ? "No preference" : `Keep ${c.toUpperCase()}`);
      b.addEventListener("click", async () => {
        const r = await run(() => api.abChoose(pair.pair, c));
        if (!r) return;
        pair.revealed = `A = ${r.a}, B = ${r.b}${r.winner ? ` — you picked ${r.winner}` : ""}`;
        render();
      });
      if (pair.revealed) b.setAttribute("disabled", "");
      choices.append(b);
    }
    view.append(choices);
    if (pair.revealed) view.append(h("p", { class: "reveal" }, pair.revealed));
  }
  return view;
}

function packView(): HTMLElement {
  const view = h("section", {});
  const pick = h("select", { id: "pack" }, h("option", { value: "" }, "choose a pack…"));
  void api.packs().then((r) => {
    for (const p of r.packs) pick.append(h("option", { value: p, ...(pack?.data.name === p ? { selected: true } : {}) }, p));
  });
  pick.addEventListener("change", async () => {
    const data = await run(() => api.pack(pick.value));
    if (data) {
      pack = { data, index: 0 };
      render();
    }
  });
  view.append(h("div", { class: "row" }, pick));
  if (pack) {
    const { data, index } = pack;
    if (index >= data.items.length) {
      view.append(h("p", {}, `Pack “${data.name}” done — thank you. Ratings are in ratings.jsonl.`));
    } else {
      const it = data.items[index]!;
      const s = it.progression.settings;
      const play = h("button", { class: "primary" }, "Play");
      play.addEventListener("click", () => playProgression(it.progression));
      const skip = h("button", {}, "Skip");
      skip.addEventListener("click", () => {
        pack!.index++;
        render();
      });
      view.append(
        h("p", { class: "muted" }, `Item ${index + 1} of ${data.items.length} · ${s.style ?? "auto"} · complexity ${s.complexity ?? "auto"} · surprise ${Math.round(s.surprise * 100)}% · ${KEYS[s.tonic]} ${s.mode}`),
        h("div", { class: "row" }, play, skip),
        strip(it.progression),
        rating(it.progression, data.name, it.item),
      );
    }
  }
  return view;
}

function render(): void {
  const keep = tab === "explore" || tab === "ab" ? snapshot() : null;
  app.replaceChildren();
  const outSel = select("output", outputs.map((o, i) => [String(i), o.name]), String(Math.max(0, outputs.indexOf(player.output!))));
  outSel.addEventListener("change", () => {
    player.stop();
    player.output = outputs[Number(outSel.value)] ?? null;
  });
  const bpm = h("input", { id: "bpm", type: "number", min: 40, max: 220, value: player.bpm });
  bpm.addEventListener("change", () => (player.bpm = Number(bpm.value)));
  const tabs = h("nav", { class: "tabs" });
  for (const [t, label] of [["explore", "Explore"], ["ab", "Blind A/B"], ["pack", "Listening pack"]] as const) {
    const b = h("button", { class: tab === t ? "tab active" : "tab" }, label);
    b.addEventListener("click", () => {
      tab = t;
      render();
    });
    tabs.append(b);
  }
  app.append(
    h("header", {}, h("h1", {}, "chordgen ", h("span", { class: "muted" }, "harness")), h("div", { class: "out" }, h("label", {}, "Output", outSel), h("label", {}, "BPM", bpm))),
    tabs,
    tab === "explore" ? exploreView() : tab === "ab" ? abView() : packView(),
    h("footer", {}, h("div", { id: "status", class: "status" }, "")),
  );
  if (keep) restore(keep);
  if (tab === "explore") {
    // Voicing and rhythm controls re-voice the current progression in place.
    for (const id of ["voicing", "voices", "smoothness", "bassinv", "rootpos", "pattern", "swing", "syncopation", "humanize", "feel", "feelamt", "strum", "bassmode", "variation", "hrhy"])
      document.getElementById(id)?.addEventListener("change", () => void revoice());
  }
  player.onChord = (i) => {
    document.querySelectorAll(".card").forEach((el) => el.classList.toggle("playing", Number((el as HTMLElement).dataset.index) === i));
  };
}

// Keep control values across re-renders.
function snapshot(): Record<string, string | boolean> {
  const out: Record<string, string | boolean> = {};
  document.querySelectorAll<HTMLInputElement | HTMLSelectElement>(".controls input, .controls select").forEach((el) => {
    out[el.id] = el instanceof HTMLInputElement && el.type === "checkbox" ? el.checked : el.value;
  });
  return out;
}

function restore(values: Record<string, string | boolean>): void {
  for (const [id, v] of Object.entries(values)) {
    const el = document.getElementById(id) as HTMLInputElement | HTMLSelectElement | null;
    if (!el) continue;
    if (el instanceof HTMLInputElement && el.type === "checkbox") el.checked = Boolean(v);
    else el.value = String(v);
  }
}

window.addEventListener("keydown", (e) => {
  if (e.code === "Space" && tab === "explore" && !(e.target instanceof HTMLInputElement)) {
    e.preventDefault();
    void generate(false);
  }
});

async function init(): Promise<void> {
  outputs = [builtInSynth];
  player.output = builtInSynth;
  // Ask for MIDI in the background: the page works (with the synth) while the prompt is open.
  void midiOutputs().then((midi) => {
    if (midi.length === 0) return;
    outputs = [...midi, builtInSynth];
    player.output = midi.find((o) => /iac|loopmidi/i.test(o.name)) ?? midi[0] ?? builtInSynth;
    render();
    status(`MIDI output: ${player.output.name}`);
  });
  const info = await run(() => api.systems());
  systems = info?.systems.map((s) => s.name) ?? [];
  voicingStyles = info?.voicing_styles ?? ["auto"];
  patterns = info?.patterns ?? ["sustain"];
  if (info && !info.engine) status("C++ engine not built (make py-engine): using the stand-in voicing", true);
  const params = new URLSearchParams(location.search);
  render();
  const packName = params.get("pack");
  if (packName) {
    tab = "pack";
    const data = await run(() => api.pack(packName));
    if (data) pack = { data, index: 0 };
    render();
  }
  status(systems.length ? `Systems: ${systems.join(", ")} · output: ${player.output?.name ?? "none"}` : "No systems loaded — run `make baseline` first.", !systems.length);
}

void init();
