"""Progression -> Standard MIDI File (chords on channel 1, bass on channel 2)."""

from __future__ import annotations

import io
from collections.abc import Sequence

import mido

from ml.voicing_stub import Voicing

PPQ = 480


def progression_midi(
    voicings: Sequence[Voicing], durations16: Sequence[int], bpm: float = 100.0
) -> bytes:
    mid = mido.MidiFile(ticks_per_beat=PPQ)
    track = mido.MidiTrack()
    mid.tracks.append(track)
    track.append(mido.MetaMessage("set_tempo", tempo=mido.bpm2tempo(bpm), time=0))
    for v, d in zip(voicings, durations16, strict=True):
        ticks = d * PPQ // 4
        on = [mido.Message("note_on", note=n, velocity=78, channel=0, time=0) for n in v.upper]
        on.append(mido.Message("note_on", note=v.bass, velocity=88, channel=1, time=0))
        off = [mido.Message("note_off", note=n, velocity=0, channel=0, time=0) for n in v.upper]
        off.append(mido.Message("note_off", note=v.bass, velocity=0, channel=1, time=0))
        off[0] = off[0].copy(time=ticks - 10)
        track.extend(on)
        track.extend(off)
        track.append(mido.MetaMessage("marker", text="", time=10))
    buf = io.BytesIO()
    mid.save(file=buf)
    return buf.getvalue()


def events_midi(events: Sequence[dict[str, object]], bpm: float = 100.0) -> bytes:
    """Engine events (PPQ times, 'on'/'off'/'cc') -> Standard MIDI File."""
    mid = mido.MidiFile(ticks_per_beat=PPQ)
    track = mido.MidiTrack()
    mid.tracks.append(track)
    track.append(mido.MetaMessage("set_tempo", tempo=mido.bpm2tempo(bpm), time=0))
    now = 0
    for e in sorted(events, key=lambda x: (float(x["ppq"]), x["type"] != "off")):  # type: ignore[arg-type]
        tick = max(0, round(float(e["ppq"]) * PPQ))  # type: ignore[arg-type]
        delta, now = tick - now, max(now, tick)
        ch, note, value = int(e["channel"]), int(e["note"]), int(e["value"])  # type: ignore[call-overload]
        if e["type"] == "on":
            msg = mido.Message("note_on", note=note, velocity=value, channel=ch, time=max(0, delta))
        elif e["type"] == "off":
            msg = mido.Message("note_off", note=note, velocity=0, channel=ch, time=max(0, delta))
        else:
            msg = mido.Message(
                "control_change", control=note, value=value, channel=ch, time=max(0, delta)
            )
        track.append(msg)
    buf = io.BytesIO()
    mid.save(file=buf)
    return buf.getvalue()
