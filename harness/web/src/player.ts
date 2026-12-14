// Plays progressions to a WebMIDI output (IAC Driver / loopMIDI) or a built-in WebAudio synth.
// Notes are scheduled 100 ms ahead of performance.now(), so playback is steady even when the
// main thread is briefly busy. Chords go to channel 1, the bass to channel 2.

import type { MidiEvent, RenderedChord } from "./api";

const LOOKAHEAD_MS = 100;
const TICK_MS = 25;

interface NoteEvent {
  time: number; // performance.now() ms
  on: boolean;
  note: number;
  channel: number;
  velocity: number;
}

export interface Output {
  name: string;
  send(e: NoteEvent): void;
  allOff(): void;
}

class MidiOut implements Output {
  constructor(private port: MIDIOutput) {}
  get name(): string {
    return this.port.name ?? "MIDI output";
  }
  send(e: NoteEvent): void {
    const status = (e.on ? 0x90 : 0x80) | (e.channel & 0x0f);
    this.port.send([status, e.note & 0x7f, e.on ? e.velocity : 0], e.time);
  }
  allOff(): void {
    for (let ch = 0; ch < 2; ch++) {
      this.port.send([0xb0 | ch, 123, 0]); // all notes off
      this.port.send([0xb0 | ch, 64, 0]); // sustain off
    }
  }
}

class SynthOut implements Output {
  name = "Built-in synth";
  private ctx: AudioContext | null = null;
  private voices = new Map<string, { osc: OscillatorNode; gain: GainNode }>();

  private context(): AudioContext {
    this.ctx ??= new AudioContext();
    return this.ctx;
  }

  send(e: NoteEvent): void {
    const ctx = this.context();
    const when = ctx.currentTime + Math.max(0, (e.time - performance.now()) / 1000);
    const id = `${e.channel}:${e.note}`;
    if (e.on) {
      const osc = ctx.createOscillator();
      const gain = ctx.createGain();
      osc.type = e.channel === 1 ? "sine" : "triangle";
      osc.frequency.value = 440 * Math.pow(2, (e.note - 69) / 12);
      const level = (e.velocity / 127) * (e.channel === 1 ? 0.22 : 0.08);
      gain.gain.setValueAtTime(0, when);
      gain.gain.linearRampToValueAtTime(level, when + 0.01);
      gain.gain.exponentialRampToValueAtTime(level * 0.5, when + 0.6);
      osc.connect(gain).connect(ctx.destination);
      osc.start(when);
      this.voices.get(id)?.osc.stop(when);
      this.voices.set(id, { osc, gain });
    } else {
      const v = this.voices.get(id);
      if (!v) return;
      v.gain.gain.cancelScheduledValues(when);
      v.gain.gain.setTargetAtTime(0, when, 0.05);
      v.osc.stop(when + 0.3);
      this.voices.delete(id);
    }
  }

  allOff(): void {
    for (const v of this.voices.values()) v.osc.stop();
    this.voices.clear();
  }
}

export const builtInSynth: Output = new SynthOut();

/** MIDI outputs. Resolves after the browser's permission prompt; never blocks the page. */
export async function midiOutputs(): Promise<Output[]> {
  if (!navigator.requestMIDIAccess) return [];
  try {
    const access = await navigator.requestMIDIAccess();
    const outs: Output[] = [];
    access.outputs.forEach((p) => outs.push(new MidiOut(p)));
    return outs;
  } catch {
    return []; // permission denied: the built-in synth still works
  }
}

export class Player {
  output: Output | null = null;
  bpm = 96;
  onChord: (index: number | null) => void = () => {};

  private timer: number | null = null;
  private queue: NoteEvent[] = [];
  private sounding = new Set<string>();
  private chordStarts: { time: number; index: number }[] = [];

  get playing(): boolean {
    return this.timer !== null;
  }

  /** Play the progression; with `loop`, repeat until stopped. */
  play(chords: RenderedChord[], loop: boolean): void {
    this.stop();
    if (!this.output || chords.length === 0) return;
    const sixteenth = 60_000 / this.bpm / 4;
    let start = performance.now() + 60;
    const total = chords.reduce((acc, c) => acc + c.duration, 0) * sixteenth;
    const schedulePass = (t0: number): void => {
      let t = t0;
      chords.forEach((c, index) => {
        const len = c.duration * sixteenth;
        this.chordStarts.push({ time: t, index });
        for (const n of c.notes) this.noteAt(t, t + len - 20, n, 0, 76);
        this.noteAt(t, t + len - 20, c.bass, 1, 90);
        t += len;
      });
    };
    schedulePass(start);
    this.timer = window.setInterval(() => {
      const now = performance.now();
      if (loop && start + total - now < 2 * LOOKAHEAD_MS + total / 2) {
        start += total;
        schedulePass(start);
      }
      this.flush(now);
      if (!loop && this.queue.length === 0 && now > start + total) this.stop();
    }, TICK_MS);
  }

  /** Play engine-rendered events (PPQ times); with `loop`, repeat every `loopPpq`. */
  playEvents(events: MidiEvent[], loopPpq: number, chords: RenderedChord[], loop: boolean): void {
    this.stop();
    if (!this.output || events.length === 0) return;
    const msPerPpq = 60_000 / this.bpm;
    let start = performance.now() + 60;
    const total = loopPpq * msPerPpq;
    let firstPass = true;
    const schedulePass = (t0: number): void => {
      for (const e of events) {
        if (e.type === "cc" || (e.first && !firstPass)) continue;  // `first`: chased notes
        this.queue.push({ time: t0 + e.ppq * msPerPpq, on: e.type === "on", note: e.note, channel: e.channel, velocity: e.value });
      }
      let t = t0;
      chords.forEach((c, index) => {
        this.chordStarts.push({ time: t, index });
        t += (c.duration / 4) * msPerPpq;
      });
      firstPass = false;
    };
    schedulePass(start);
    this.timer = window.setInterval(() => {
      const now = performance.now();
      if (loop && start + total - now < 2 * LOOKAHEAD_MS + total / 2) {
        start += total;
        schedulePass(start);
      }
      this.flush(now);
      if (!loop && this.queue.length === 0 && now > start + total) this.stop();
    }, TICK_MS);
  }

  /** One hit of a single chord (audition). */
  audition(c: RenderedChord): void {
    this.play([{ ...c, duration: 8 }], false);
  }

  stop(): void {
    if (this.timer !== null) window.clearInterval(this.timer);
    this.timer = null;
    const now = performance.now();
    for (const id of this.sounding) {
      const [ch, note] = id.split(":").map(Number) as [number, number];
      this.output?.send({ time: now, on: false, note, channel: ch, velocity: 0 });
    }
    this.sounding.clear();
    this.output?.allOff();
    this.queue = [];
    this.chordStarts = [];
    this.onChord(null);
  }

  private noteAt(on: number, off: number, note: number, channel: number, velocity: number): void {
    this.queue.push({ time: on, on: true, note, channel, velocity });
    this.queue.push({ time: off, on: false, note, channel, velocity: 0 });
  }

  private flush(now: number): void {
    this.queue.sort((a, b) => a.time - b.time || Number(a.on) - Number(b.on));
    while (this.queue.length > 0 && this.queue[0]!.time < now + LOOKAHEAD_MS) {
      const e = this.queue.shift()!;
      const id = `${e.channel}:${e.note}`;
      if (e.on) this.sounding.add(id);
      else this.sounding.delete(id);
      this.output?.send(e);
    }
    while (this.chordStarts.length > 0 && this.chordStarts[0]!.time <= now) {
      this.onChord(this.chordStarts.shift()!.index);
    }
  }
}
