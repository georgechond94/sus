"""Export a checkpoint for the C++ device: weights.bin (+ vocab.json, rerank.json, index).

    uv run python -m ml.model.export artifacts/model/base/best.pt artifacts/export/base
    uv run python -m ml.model.export --tiny-golden      # tests/golden/tiny_model.* (parity test)

weights.bin ("CGW1"), little-endian:
    magic "CGW1" | u32 version=1 | u32 n_layers d_model n_heads d_ff vocab context |
    f32 rope_base | 64 bytes vocab hash (ascii hex) |
    f32 tensors in order: embed[V,d]; per layer: n1[d], qkv[3d,d], out[d,d], n2[d],
    w_gate[ff,d], w_up[ff,d], w_down[d,ff]; final norm[d].
The device refuses a weights file whose vocab hash does not match its vocab.json.
"""

from __future__ import annotations

import argparse
import json
import shutil
import struct
from dataclasses import replace
from pathlib import Path

import numpy as np
import torch

from ml.model.tokenizer import Vocab
from ml.model.transformer import HarmonyTransformer, ModelConfig

MAGIC = b"CGW1"
GOLDEN = Path(__file__).resolve().parents[2] / "tests" / "golden"


def tensors_in_order(model: HarmonyTransformer) -> list[np.ndarray]:
    sd = {k: v.detach().float().cpu().numpy() for k, v in model.state_dict().items()}
    out = [sd["embed.weight"]]
    for i in range(model.cfg.n_layers):
        p = f"blocks.{i}."
        out += [sd[p + "n1.weight"], sd[p + "attn.qkv.weight"], sd[p + "attn.out.weight"],
                sd[p + "n2.weight"], sd[p + "w_gate.weight"], sd[p + "w_up.weight"],
                sd[p + "w_down.weight"]]  # fmt: skip
    out.append(sd["norm.weight"])
    return out


def write_weights(model: HarmonyTransformer, vocab_hash: str, path: Path) -> None:
    c = model.cfg
    with open(path, "wb") as f:
        f.write(MAGIC)
        f.write(
            struct.pack("<7I", 1, c.n_layers, c.d_model, c.n_heads, c.d_ff, c.vocab_size, c.context)
        )
        f.write(struct.pack("<f", c.rope_base))
        f.write(vocab_hash.encode("ascii").ljust(64, b"\0"))
        for t in tensors_in_order(model):
            f.write(np.ascontiguousarray(t, dtype="<f4").tobytes())


def load_checkpoint(path: Path) -> tuple[HarmonyTransformer, Vocab]:
    ckpt = torch.load(path, map_location="cpu", weights_only=False)
    model = HarmonyTransformer(ModelConfig(**ckpt["config"]))
    model.load_state_dict(ckpt["model"])
    return model.eval(), Vocab.from_json(ckpt["vocab"])


def export(checkpoint: Path, out: Path) -> None:
    model, vocab = load_checkpoint(checkpoint)
    out.mkdir(parents=True, exist_ok=True)
    write_weights(model, vocab.hash, out / "weights.bin")
    (out / "vocab.json").write_text(json.dumps(vocab.to_json(), indent=1))
    root = Path(__file__).resolve().parents[2]
    shutil.copy(root / "config" / "rerank.json", out / "rerank.json")
    index = root / "artifacts" / "index"
    if (index / "runs6.npy").exists():
        write_bloom(np.load(index / "runs6.npy"), out / "memorised.bloom")
        shutil.copy(index / "cliches.json", out / "cliches.json")
    card = checkpoint.parent / "model_card.json"
    if card.exists():
        shutil.copy(card, out / "model_card.json")
    print(f"exported {checkpoint} -> {out} ({(out / 'weights.bin').stat().st_size / 1e6:.1f} MB)")


def write_bloom(hashes: np.ndarray, path: Path, fp_rate: float = 0.01) -> None:
    """Bloom filter over the 64-bit run hashes: k probes derived from the hash itself
    (double hashing h1 + i*h2), m bits. Format: u64 m, u32 k, then m/8 bytes."""
    n = max(len(hashes), 1)
    m = int(-n * np.log(fp_rate) / (np.log(2) ** 2))
    m = (m + 63) // 64 * 64
    k = max(1, round(m / n * np.log(2)))
    bits = np.zeros(m // 8, dtype=np.uint8)
    h = hashes.astype(np.uint64)
    h1 = h & np.uint64(0xFFFFFFFF)
    h2 = (h >> np.uint64(32)) | np.uint64(1)
    for i in range(k):
        idx = (h1 + np.uint64(i) * h2) % np.uint64(m)
        np.bitwise_or.at(
            bits,
            (idx >> np.uint64(3)).astype(np.int64),
            (np.uint8(1) << (idx & np.uint64(7)).astype(np.uint8)),
        )
    with open(path, "wb") as f:
        f.write(struct.pack("<QI", m, k))
        f.write(bits.tobytes())


def tiny_golden() -> None:
    """A tiny random model plus reference logits for the C++ parity test."""
    torch.manual_seed(1234)
    cfg = ModelConfig(vocab_size=40, n_layers=2, d_model=32, n_heads=4, context=64, dropout=0.0)
    model = HarmonyTransformer(cfg).eval()
    with torch.no_grad():  # make the weights less trivial than the init
        for p in model.parameters():
            p.add_(torch.randn_like(p) * 0.05)
    write_weights(model, "0" * 64, GOLDEN / "tiny_model.bin")
    rng = np.random.default_rng(7)
    cases = []
    for length in (1, 5, 17, 40):
        tokens = rng.integers(0, 40, size=length).tolist()
        with torch.no_grad():
            logits, _ = model(torch.tensor([tokens]))
        cases.append({"tokens": tokens, "last_logits": logits[0, -1].tolist(),
                      "all_logits_row3": logits[0, min(3, length - 1)].tolist()})  # fmt: skip
    (GOLDEN / "tiny_model_logits.json").write_text(json.dumps({"cases": cases}))
    print("wrote tests/golden/tiny_model.{bin,_logits.json}")


def tiny_export_golden() -> None:
    """A random 2-layer model with the real vocab layout, exported like a release (C++
    composer tests: grammar, locks, filters, determinism)."""
    vocab = Vocab.from_json(json.loads((GOLDEN / "random.json").read_text())["vocab"])
    torch.manual_seed(5)
    cfg = ModelConfig(
        vocab_size=len(vocab), n_layers=2, d_model=32, n_heads=4, context=128, dropout=0.0
    )
    model = HarmonyTransformer(cfg).eval()
    out = GOLDEN / "tiny_export"
    out.mkdir(exist_ok=True)
    write_weights(model, vocab.hash, out / "weights.bin")
    (out / "vocab.json").write_text(json.dumps(vocab.to_json(), indent=1))
    shutil.copy(Path(__file__).resolve().parents[2] / "config" / "rerank.json", out / "rerank.json")
    print("wrote tests/golden/tiny_export/")


def timing_golden() -> None:
    """Harmonic-rhythm planning for every chord count x pace x loop (+ fixed bars and locked
    lengths): the C++ composer must plan exactly the same (tests/golden/timing.json)."""
    from ml.core.controls import HarmonicRhythm
    from ml.model.controls import Request, bar_choices, timing_plan
    from ml.model.sample import reach_for

    cases = []
    paces: list[HarmonicRhythm | None] = [None, *HarmonicRhythm]
    for n in range(1, 17):
        for loop in (True, False):
            for pace in paces:
                for bars, generated, locked_sum in [(None, n, 0), (n, n, 0), (2, n, 0),
                                                    (4, max(1, n - 1), 16)]:  # fmt: skip
                    req = Request(length=n, loop=loop, pace=pace, bars=bars)
                    plan = timing_plan(req, reach_for, generated, locked_sum)
                    cases.append({
                        "n": n, "loop": loop, "pace": pace.value if pace else None,
                        "bars": bars, "generated": generated, "locked_sum": locked_sum,
                        "choices": bar_choices(n, bars, pace, loop),
                        "plan": None if plan is None else {
                            "hrhy": plan.hrhy.value, "totals": sorted(plan.totals),
                            "min_duration": plan.min_duration,
                        },
                    })  # fmt: skip
    (GOLDEN / "timing.json").write_text(json.dumps(cases, indent=0) + "\n")
    print(f"wrote tests/golden/timing.json ({len(cases)} cases)")


def features_golden() -> None:
    """Reranker features on seeded random progressions, for the C++ parity test."""
    import random

    from ml.core.chord import EXTENSIONS, QUALITIES, Chord
    from ml.core.codec import harmony_key
    from ml.core.key import Mode
    from ml.data.labels import cycle_period, loops, window_complexity
    from ml.model.controls import bigram_set, tension_arc, variety
    from ml.model.index import runs

    def case(chords: list[Chord], mode: Mode) -> dict[str, object]:
        other = chords[::-1]
        sa, sb = bigram_set(chords), bigram_set(other)
        return {
            "chords": [c.to_json() for c in chords], "mode": mode.value,
            "complexity": window_complexity(chords, mode), "loops": loops(chords),
            "cycle_period": cycle_period(chords),
            "tension_arc": tension_arc(chords, mode), "variety": variety(chords),
            "similarity_to_reversed": len(sa & sb) / max(len(sa | sb), 1),
            "harmony_key": harmony_key(chords), "runs": [str(h) for h in runs(chords)],
        }  # fmt: skip

    rng = random.Random(99)
    cases = []
    for _ in range(300):
        n = rng.randint(1, 12)
        chords = [
            Chord(rng.randrange(12), rng.choice(QUALITIES),
                  tuple(e for e in EXTENSIONS if rng.random() < 0.15),
                  rng.randrange(12) if rng.random() < 0.2 else None)
            for _ in range(n)
        ]  # fmt: skip
        if rng.random() < 0.3 and n > 2:  # some immediate repeats
            chords[1] = chords[0]
        mode = rng.choice([Mode.MAJOR, Mode.MINOR, Mode.DORIAN, Mode.MIXOLYDIAN])
        cases.append(case(chords, mode))
    # Repeated cycles (cycle_period): whole and partial passes, varied lengths, and near
    # misses with one chord changed. A separate generator keeps the cases above unchanged.
    rng2 = random.Random(7)
    for _ in range(80):
        p = rng2.randint(1, 5)
        cycle = [
            Chord(rng2.randrange(12), rng2.choice(QUALITIES), (),
                  rng2.randrange(12) if rng2.random() < 0.2 else None)
            for _ in range(p)
        ]  # fmt: skip
        n = rng2.randint(2 * p, 16)
        chords = [replace(cycle[i % p], duration=rng2.choice((None, 4, 8, 16))) for i in range(n)]
        if rng2.random() < 0.3:
            i = rng2.randrange(n)
            chords[i] = replace(chords[i], degree=(chords[i].degree + 1) % 12)
        cases.append(case(chords, Mode.MAJOR))
    (GOLDEN / "features.json").write_text(json.dumps({"cases": cases}, indent=0))
    print("wrote tests/golden/features.json")


def parity_cases(checkpoint: Path, out: Path, n: int = 8) -> None:
    """Reference logits (PyTorch, fp32, CPU) at every position of real test windows, for the
    C++ forward-pass parity check (tools/model_parity; spec M3: within 1e-4)."""
    model, _ = load_checkpoint(checkpoint)
    model = model.float()
    from ml.model.data import OUT as DATA_OUT
    from ml.model.data import Split

    te = Split.load(DATA_OUT / "test.npz")
    rng = np.random.default_rng(0)
    cases = []
    for i in rng.choice(len(te), size=n, replace=False):
        a, b = int(te.offsets[i]), int(te.offsets[i + 1])
        tokens = [int(t) for t in te.controls[i]] + [int(t) for t in te.tokens[a:b]]
        tokens = tokens[: model.cfg.context]
        with torch.no_grad():
            logits, _ = model(torch.tensor([tokens]))
        cases.append({"tokens": tokens, "logits": logits[0].tolist()})
    out.write_text(json.dumps({"cases": cases}))
    print(f"wrote {out}: {len(cases)} windows, {sum(len(c['tokens']) for c in cases)} positions")


def onnx_check(checkpoint: Path, cases_path: Path, out: Path) -> float:
    """Exports the full-sequence forward to ONNX (a later JUCE build may run it with ONNX
    Runtime) and returns the largest |logit| difference from PyTorch on the parity cases.
    Spec M3: within 1e-4. The device itself runs the hand-written C++ pass (ADR 0007)."""
    import onnxruntime as ort

    model, _ = load_checkpoint(checkpoint)
    model = model.float()

    class Logits(torch.nn.Module):
        def __init__(self, m: torch.nn.Module) -> None:
            super().__init__()
            self.m = m

        def forward(self, tokens: torch.Tensor) -> torch.Tensor:
            logits, _ = self.m(tokens)
            return logits  # type: ignore[no-any-return]

    example = torch.zeros(1, 16, dtype=torch.long)
    t = torch.export.Dim.DYNAMIC
    torch.onnx.export(
        Logits(model).eval(), (example,), str(out), input_names=["tokens"],
        output_names=["logits"], dynamic_shapes={"tokens": {1: t}}, dynamo=True,
        external_data=False,
    )  # fmt: skip
    sess = ort.InferenceSession(str(out), providers=["CPUExecutionProvider"])
    worst = 0.0
    for case in json.loads(cases_path.read_text())["cases"]:
        tokens = np.array([case["tokens"]], dtype=np.int64)
        got = sess.run(["logits"], {"tokens": tokens})[0][0]
        worst = max(worst, float(np.abs(got - np.array(case["logits"], dtype=np.float32)).max()))
    print(f"ONNX {out} ({out.stat().st_size / 1e6:.1f} MB): max |logit diff| {worst:.3g}")
    return worst


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("checkpoint", nargs="?", type=Path)
    ap.add_argument("out", nargs="?", type=Path)
    ap.add_argument("--tiny-golden", action="store_true")
    ap.add_argument("--features-golden", action="store_true")
    ap.add_argument("--tiny-export", action="store_true")
    ap.add_argument("--timing-golden", action="store_true")
    ap.add_argument("--parity", action="store_true", help="checkpoint out.json: parity cases")
    ap.add_argument("--onnx", type=Path, help="with --parity: also export ONNX here and check it")
    args = ap.parse_args(argv)
    if args.parity:
        parity_cases(args.checkpoint, args.out)
        if args.onnx is not None and onnx_check(args.checkpoint, args.out, args.onnx) >= 1e-4:
            raise SystemExit("ONNX logits differ from PyTorch by 1e-4 or more")
        return 0
    if args.tiny_golden:
        tiny_golden()
    elif args.features_golden:
        features_golden()
    elif args.tiny_export:
        tiny_export_golden()
    elif args.timing_golden:
        timing_golden()
    else:
        export(args.checkpoint, args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
