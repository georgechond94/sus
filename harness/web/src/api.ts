// Typed client for the harness server (harness/server/app.py).

export interface ChordJson {
  degree: number;
  quality: string;
  extensions: string[];
  bass: number | null;
  duration: number | null;
}

export interface RenderedChord {
  chord: ChordJson;
  symbol: string;
  roman: string;
  notes: number[];
  bass: number;
  duration: number; // 16th notes
}

export interface Settings {
  length: number;
  style: string | null;
  complexity: number | null;
  mode: string;
  loop: boolean;
  surprise: number;
  tonic: number;
  voicing: string;
  voices: number;
  smoothness: number;
  root_position: boolean;
  bass_inversions: number;
  overrides: ChordOverride[] | null;
  pattern: string;
  swing: number;
  syncopation: number;
  feel: string;
  feel_amount: number;
  humanize_ms: number;
  strum_ms: number;
  bass_mode: string;
  harmonic_rhythm: "natural" | "even";
  bars: number;
  pace: "slow" | "medium" | "fast";
  variation: number;
  bpm: number;
}

export type BassChoice = "auto" | "root" | "third" | "fifth" | "seventh";
export interface ChordOverride {
  bass: BassChoice;
  shift: number;
}

export interface MidiEvent {
  ppq: number;
  type: "on" | "off" | "cc";
  channel: number;
  note: number;
  value: number;
  first?: boolean;  // only on the first pass: notes already sounding at the loop start
}

export interface Progression {
  id: string;
  system?: string;
  model_version?: string;
  settings: Settings;
  seed: number;
  chords: RenderedChord[];
  events: MidiEvent[] | null; // rendered by the C++ rhythm engine, when built
  loop_ppq: number | null;
}

export interface PackItem {
  item: number;
  system: string;
  progression: Progression;
}

export interface Pack {
  name: string;
  items: PackItem[];
}

async function post<T>(url: string, body: unknown): Promise<T> {
  const r = await fetch(url, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  if (!r.ok) throw new Error(`${url}: ${r.status} ${await r.text()}`);
  return (await r.json()) as T;
}

async function get<T>(url: string): Promise<T> {
  const r = await fetch(url);
  if (!r.ok) throw new Error(`${url}: ${r.status} ${await r.text()}`);
  return (await r.json()) as T;
}

export const api = {
  systems: () =>
    get<{ systems: { name: string; version: string }[]; voicing_styles: string[]; patterns: string[]; engine: boolean }>(
      "/api/systems",
    ),
  generate: (body: {
    system: string;
    settings: Settings;
    seed: number | null;
    chords?: ChordJson[];
    locked?: boolean[];
  }) => post<Progression>("/api/generate", body),
  render: (body: { system: string; settings: Settings; seed: number; chords: ChordJson[] }) =>
    post<Progression>("/api/render", body),
  ab: (settings: Settings, systems: [string, string]) =>
    post<{ pair_id: string; a: Progression; b: Progression }>("/api/ab", { settings, systems }),
  abChoose: (pair_id: string, choice: "a" | "b" | "same") =>
    post<{ winner: string | null; a: string; b: string }>("/api/ab/choose", { pair_id, choice }),
  rate: (progression: Progression, rating: number, word: string, pack?: string, item?: number) =>
    post<{ ok: string }>("/api/rate", { progression, rating, word, pack: pack ?? null, item: item ?? null }),
  packs: () => get<{ packs: string[] }>("/api/packs"),
  pack: (name: string) => get<Pack>(`/api/packs/${encodeURIComponent(name)}`),
  async midi(progression: Progression): Promise<Blob> {
    const r = await fetch("/api/midi", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(progression),
    });
    return r.blob();
  },
};
