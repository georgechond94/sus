"""`make listen PACK=m2`: write a listening pack (JSON + .mid files) and open it in the harness.

A pack has 40 progressions (spec "Listening tests"): 8 per complexity level, across 4 styles,
at surprise 0%, 50% and 100%. Every item records its system, model version, settings and seed,
so a rating can always be traced back and the progression regenerated.

    uv run python -m ml.eval.listening m2 --systems markov
"""

from __future__ import annotations

import argparse
import hashlib
import itertools
import json
import time
import webbrowser
from dataclasses import asdict
from pathlib import Path

from harness.server.midi import events_midi, progression_midi
from harness.server.render import render
from harness.server.systems import Settings, available_systems
from ml.core.chord import Chord, Extension, Quality
from ml.core.format import chord_symbol, roman_numeral
from ml.core.key import Key
from ml.voicing_stub import Voicing

PACKS = Path("data/packs")
STYLES = ("pop", "jazz", "rock", "soulrnb")
SURPRISE = (0.0, 0.5, 1.0)


def grid(name: str) -> list[tuple[Settings, int]]:
    """40 (settings, seed) pairs, deterministic for a given pack name."""
    base = int(hashlib.sha1(name.encode()).hexdigest()[:8], 16)
    out = []
    cycle = itertools.cycle(itertools.product(STYLES, SURPRISE))
    for cplx in range(1, 6):
        for k in range(8):
            style, surprise = next(cycle)
            s = Settings(
                length=(4, 8, 4, 6)[k % 4],
                style=style,
                complexity=cplx,
                mode="minor" if k % 4 == 3 else "major",
                loop=k % 2 == 0,
                surprise=surprise,
                tonic=(0, 7, 2, 5, 9, 3, 10, 4)[k],
            )
            out.append((s, base + cplx * 100 + k))
    return out


# Grooves pack (M6): fixed, idiomatic progressions so only the rhythm is judged.
ChordSpec = tuple[int, str, list[str]]
GROOVE_PROGRESSIONS: dict[str, tuple[list[ChordSpec], str, int]] = {
    "ii-V-I-vi (jazz)": (
        [(2, "min7", ["9"]), (7, "dom7", ["13"]), (0, "maj7", ["9"]), (9, "dom7", ["b9"])],
        "jazz",
        4,
    ),
    "I-V-vi-IV (pop)": (
        [(0, "maj", []), (7, "maj", []), (9, "min", []), (5, "maj", ["add9"])],
        "pop",
        2,
    ),
    "i-bVI-bIII-bVII (minor pop)": (
        [(0, "min", []), (8, "maj", []), (3, "maj", []), (10, "maj", [])],
        "pop",
        2,
    ),
    "neo-soul ii-V (Dm9 G13 Cmaj9 Am11)": (
        [(2, "min7", ["9"]), (7, "dom7", ["13"]), (0, "maj7", ["9"]), (9, "min7", ["11"])],
        "soulrnb",
        4,
    ),
}
GROOVES = [  # (pattern, swing, humanize_ms, strum_ms, syncopation, variation, bass_mode, bpm)
    ("sustain", 0.5, 0, 0, 0.0, 0.0, "root", 80),
    ("pulse_quarters", 0.5, 6, 0, 0.0, 0.2, "root", 96),
    ("pulse_8ths", 0.6, 8, 0, 0.2, 0.3, "alternate", 110),
    ("charleston", 0.62, 6, 0, 0.0, 0.3, "walking", 140),
    ("two_feel", 0.64, 8, 0, 0.0, 0.2, "walking", 120),
    ("anticipation", 0.5, 6, 0, 0.5, 0.2, "root", 100),
    ("neo_soul_push", 0.58, 12, 20, 0.3, 0.4, "root", 84),
    ("house_stabs", 0.5, 2, 0, 0.0, 0.2, "root", 124),
    ("reggae_skank", 0.55, 6, 15, 0.0, 0.2, "root", 76),
    ("bossa_comp", 0.5, 6, 0, 0.0, 0.3, "root", 130),
    ("gospel_shout", 0.6, 6, 10, 0.2, 0.3, "alternate", 112),
    ("broken_chord", 0.5, 6, 0, 0.0, 0.2, "root", 90),
    ("arp_up", 0.5, 4, 0, 0.0, 0.0, "pedal", 110),
    ("arp_down", 0.55, 4, 0, 0.0, 0.0, "root", 100),
    ("arp_updown", 0.5, 4, 0, 0.0, 0.2, "root", 120),
    ("arp_random", 0.5, 4, 0, 0.0, 0.3, "root", 105),
    ("arp_as_played", 0.58, 4, 0, 0.0, 0.0, "root", 96),
    ("strum_8ths", 0.5, 8, 45, 0.3, 0.3, "root", 104),
    ("strum_16ths", 0.56, 8, 30, 0.2, 0.4, "root", 92),
    ("pulse_8ths", 0.5, 0, 0, 0.0, 0.0, "off", 100),
]


def build_grooves(name: str) -> Path:
    from harness.server.engine import ENGINE, render_events

    if ENGINE is None:
        raise SystemExit("the grooves pack needs the C++ engine: run `make py-engine`")
    folder = PACKS / name
    folder.mkdir(parents=True, exist_ok=True)
    items = []
    progs = list(GROOVE_PROGRESSIONS.items())
    i = 0
    for g, (pattern, swing, hum, strum, sync, var, bass, bpm) in enumerate(GROOVES):
        for half in range(2):  # every groove on two progressions -> 40 items
            title, (spec, style, cplx) = progs[(2 * g + half) % len(progs)]
            chords = [Chord(d, Quality(q), tuple(Extension(e) for e in ext)) for d, q, ext in spec]
            s = Settings(
                length=len(chords),
                style=style,
                complexity=cplx,
                tonic=(0, 5, 7, 10)[i % 4],
                voicing="auto",
                pattern=pattern,
                swing=swing,
                humanize_ms=hum,
                strum_ms=strum,
                syncopation=sync,
                variation=var,
                bass_mode=bass,
                bpm=float(bpm),
            )
            seed = 1000 + i
            rendered = render_events(
                chords,
                s.tonic,
                {"style": s.voicing, "complexity": cplx},
                pattern,
                {
                    "swing": swing,
                    "humanize_ms": hum,
                    "strum_ms": strum,
                    "syncopation": sync,
                    "variation": var,
                    "bass_mode": bass,
                    "tempo_bpm": bpm,
                    "seed": seed,
                },
                bars=len(chords),
            )
            assert rendered is not None
            events, loop_ppq = rendered
            prog = {
                "id": f"{name}-{i + 1}",
                "system": "fixed",
                "model_version": "grooves",
                "settings": {**asdict(s), "title": title},
                "seed": seed,
                "events": events,
                "loop_ppq": loop_ppq,
                "chords": [
                    {
                        "chord": c.to_json(),
                        "symbol": chord_symbol(c, Key(s.tonic)),
                        "roman": roman_numeral(c, Key(s.tonic)),
                        "notes": [],
                        "bass": 0,
                        "duration": 16,
                    }
                    for c in chords
                ],
            }
            # Two passes in the .mid file so variation between repeats is audible.
            two = list(events) + [
                {**e, "ppq": float(e["ppq"]) + loop_ppq}  # type: ignore[arg-type]
                for e in events
                if not e.get("first")
            ]
            (folder / f"{i + 1:02d}.mid").write_bytes(events_midi(two, bpm))
            items.append({"item": i + 1, "system": "fixed", "progression": prog})
            i += 1
    pack = {"name": name, "created": time.strftime("%Y-%m-%d %H:%M"), "items": items}
    (folder / "pack.json").write_text(json.dumps(pack, indent=1, ensure_ascii=False))
    return folder


# Feel pack (ADR 0010-0012): the same progression mechanical vs human, shuffled, rated blind.
FEEL_PATTERNS = {  # style -> (pattern, swing, bass mode, bpm)
    "pop": ("pulse_8ths", 0.5, "root", 100),
    "rock": ("strum_8ths", 0.5, "root", 112),
    "jazz": ("two_feel", 0.62, "walking", 132),
    "soulrnb": ("neo_soul_push", 0.56, "root", 86),
}
MECHANICAL = {"harmonic_rhythm": "even", "syncopation": 0.0, "feel": "straight"}
HUMAN = {"harmonic_rhythm": "natural", "syncopation": 0.17, "feel": "laid_back"}


def build_feel(name: str) -> Path:
    """40 items: 20 progressions (Markov, data rhythms), each as mechanical and as human."""
    import random

    systems = available_systems()
    system = systems["markov"]
    folder = PACKS / name
    folder.mkdir(parents=True, exist_ok=True)
    base = int(hashlib.sha1(name.encode()).hexdigest()[:8], 16)
    cycle = itertools.cycle(STYLES)
    entries = []
    for k in range(20):
        style = next(cycle)
        pattern, swing, bass, bpm = FEEL_PATTERNS[style]
        s = Settings(
            length=(4, 5, 6, 8, 3)[k % 5],
            style=style,
            complexity=(2, 3, 4)[k % 3] if style != "jazz" else 4,
            mode="minor" if k % 4 == 3 else "major",
            loop=True,
            surprise=0.3,
            tonic=(0, 7, 2, 5, 9, 3, 10, 4)[k % 8],
            voicing="auto",
            pattern=pattern,
            swing=swing,
            bass_mode=bass,
            bpm=float(bpm),
        )
        seed = base + k
        chords = system.generate(Settings(**{**asdict(s), **HUMAN}), seed)
        for label, delta in (("mechanical", MECHANICAL), ("human", HUMAN)):
            s2 = Settings(**{**asdict(s), **delta})
            entries.append((label, k, s2, seed, render(system, s2, seed, chords)))
    random.Random(base).shuffle(entries)
    items = []
    for i, (label, k, s2, _seed, prog) in enumerate(entries):
        prog["system"] = label  # hidden in the pack view; kept for the analysis
        prog["settings"] = {**asdict(s2), "pair": k}
        events, loop_ppq = prog["events"], prog["loop_ppq"]
        two = list(events) + [
            {**e, "ppq": float(e["ppq"]) + loop_ppq} for e in events if not e.get("first")
        ]
        (folder / f"{i + 1:02d}.mid").write_bytes(events_midi(two, s2.bpm))
        items.append({"item": i + 1, "system": label, "progression": prog})
    pack = {"name": name, "created": time.strftime("%Y-%m-%d %H:%M"), "items": items}
    (folder / "pack.json").write_text(json.dumps(pack, indent=1, ensure_ascii=False))
    return folder


def build_soul(name: str) -> Path:
    """Soul follow-up to feel1: neo_soul_push with its old built-in lateness vs without (Feel
    supplies it now). Same chords and settings; 8 progressions x 2, shuffled."""
    import random
    import shutil
    import tempfile

    import ml.engine as engine

    system = available_systems()["markov"]
    folder = PACKS / name
    folder.mkdir(parents=True, exist_ok=True)
    old = folder / "neo_soul_push_nudged.json"
    if not old.exists():
        raise SystemExit(f"{old} missing: the old pattern version to compare against")
    base = int(hashlib.sha1(name.encode()).hexdigest()[:8], 16)
    pattern, swing, bass, bpm = FEEL_PATTERNS["soulrnb"]
    entries = []
    with tempfile.TemporaryDirectory() as tmp:
        old_dir = Path(tmp)
        for f in engine.PATTERNS_DIR.glob("*.json"):
            shutil.copy(f, old_dir / f.name)
        shutil.copy(old, old_dir / "neo_soul_push.json")
        for k in range(8):
            s = Settings(
                length=(4, 5, 6, 8)[k % 4],
                style="soulrnb",
                complexity=(3, 4)[k % 2],
                mode="minor" if k % 3 == 2 else "major",
                loop=True,
                surprise=0.3,
                tonic=(5, 0, 3, 10, 7, 2, 8, 4)[k],
                voicing="auto",
                pattern=pattern,
                swing=swing,
                bass_mode=bass,
                bpm=float(bpm),
                **HUMAN,  # type: ignore[arg-type]
            )
            seed = base + k
            chords = system.generate(s, seed)
            new = render(system, s, seed, chords)
            saved = engine.PATTERNS_DIR
            engine.PATTERNS_DIR = old_dir
            try:
                nudged = render(system, s, seed, chords)
            finally:
                engine.PATTERNS_DIR = saved
            entries += [("nudged", k, s, nudged), ("plain", k, s, new)]
    random.Random(base).shuffle(entries)
    items = []
    for i, (label, k, s2, prog) in enumerate(entries):
        prog["system"] = label
        prog["settings"] = {**asdict(s2), "pair": k}
        events, loop_ppq = prog["events"], prog["loop_ppq"]
        two = list(events) + [
            {**e, "ppq": float(e["ppq"]) + loop_ppq} for e in events if not e.get("first")
        ]
        (folder / f"{i + 1:02d}.mid").write_bytes(events_midi(two, s2.bpm))
        items.append({"item": i + 1, "system": label, "progression": prog})
    pack = {"name": name, "created": time.strftime("%Y-%m-%d %H:%M"), "items": items}
    (folder / "pack.json").write_text(json.dumps(pack, indent=1, ensure_ascii=False))
    return folder


def build(name: str, system_names: list[str]) -> Path:
    systems = available_systems()
    missing = [s for s in system_names if s not in systems]
    if missing:
        raise SystemExit(f"systems not available: {missing} (have {sorted(systems)})")
    folder = PACKS / name
    folder.mkdir(parents=True, exist_ok=True)
    items = []
    for i, (settings, seed) in enumerate(grid(name)):
        system = systems[system_names[i % len(system_names)]]
        prog = render(system, settings, seed, system.generate(settings, seed))
        chords = prog["chords"]
        midi = progression_midi(
            [Voicing(tuple(c["notes"]), c["bass"]) for c in chords], [c["duration"] for c in chords]
        )
        (folder / f"{i + 1:02d}.mid").write_bytes(midi)
        items.append({"item": i + 1, "system": system.name, "progression": prog})
    pack = {"name": name, "created": time.strftime("%Y-%m-%d %H:%M"), "items": items}
    (folder / "pack.json").write_text(json.dumps(pack, indent=1, ensure_ascii=False))
    return folder


def build_ab(name: str, a: str = "transformer", b: str = "markov") -> Path:
    """Blind pairs (spec M3: the model must win >= 70%): every other grid setting, generated
    by both systems with the same settings and seed. Order is random within each pair; the
    pack view never shows the system. Compare the two ratings of each `pair`."""
    import random

    systems = available_systems()
    missing = [x for x in (a, b) if x not in systems]
    if missing:
        raise SystemExit(f"systems not available: {missing} (have {sorted(systems)})")
    folder = PACKS / name
    folder.mkdir(parents=True, exist_ok=True)
    rng = random.Random(int(hashlib.sha1(name.encode()).hexdigest()[:8], 16))
    items: list[dict[str, object]] = []
    for k, (settings, seed) in enumerate(grid(name)[::2]):
        pair = [systems[a], systems[b]]
        rng.shuffle(pair)
        for system in pair:
            prog = render(system, settings, seed, system.generate(settings, seed))
            prog["settings"] = {**prog["settings"], "pair": k}
            # The rendered events (what the harness plays); lengths may not be whole 16ths.
            midi = events_midi(list(prog["events"]), settings.bpm)
            (folder / f"{len(items) + 1:02d}.mid").write_bytes(midi)
            items.append({"item": len(items) + 1, "system": system.name, "progression": prog})
    pack = {"name": name, "created": time.strftime("%Y-%m-%d %H:%M"), "items": items}
    (folder / "pack.json").write_text(json.dumps(pack, indent=1, ensure_ascii=False))
    return folder


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("name")
    ap.add_argument("--systems", default="markov", help="comma-separated, alternated per item")
    ap.add_argument("--open", action="store_true", help="open the pack in the running harness")
    ap.add_argument("--grooves", action="store_true", help="M6 grooves pack (fixed progressions)")
    ap.add_argument("--feel", action="store_true", help="mechanical vs human pack (ADR 0010-0012)")
    ap.add_argument("--soul", action="store_true", help="neo-soul pattern old vs new")
    ap.add_argument("--ab", action="store_true", help="blind pairs: transformer vs markov (M3)")
    args = ap.parse_args(argv)
    if args.ab:
        folder = build_ab(args.name)
    elif args.soul:
        folder = build_soul(args.name)
    elif args.feel:
        folder = build_feel(args.name)
    elif args.grooves:
        folder = build_grooves(args.name)
    else:
        folder = build(args.name, args.systems.split(","))
    n_items = len(json.loads((folder / "pack.json").read_text())["items"])
    print(f"wrote {folder}/pack.json and {n_items} .mid files")
    if args.open:
        webbrowser.open(f"http://localhost:8765/?pack={args.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
