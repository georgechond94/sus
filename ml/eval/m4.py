"""M4 calibration and metrics (docs/DESIGN.md "Evaluation").

    uv run python -m ml.eval.m4 calibrate   # surprise band, complexity targets -> rerank.json
    uv run python -m ml.eval.m4 metrics     # artifacts/eval/m4.json

Targets: complexity rises strictly from slider 1 to 5; mean high-surprisal chords within +-0.5
of the twist budget; memorisation < 2%; loop closure > 95%; style accuracy > 70% for jazz,
pop and gospel; p95 latency for 64 x 8 chords (measured here in PyTorch; the device's C++
inference is measured in M7).
"""

from __future__ import annotations

import argparse
import itertools
import json
import pickle
import time
from collections import Counter
from pathlib import Path

import numpy as np
import numpy.typing as npt
import pyarrow.parquet as pq
import torch
from sklearn.feature_extraction import DictVectorizer
from sklearn.linear_model import LogisticRegression

from ml.core.chord import Chord
from ml.core.codec import decode_chords
from ml.core.controls import Style
from ml.core.key import Mode
from ml.data.labels import cycle_period, loops, window_complexity
from ml.eval.metrics import REPORT
from ml.model.controls import CONFIG, Request, load_composer
from ml.model.data import OUT, Split
from ml.model.index import OUT as INDEX
from ml.model.index import CorpusIndex, load_run_songs, rarest_copy

CHECKPOINT = Path("artifacts/model/base/best.pt")
DATA = Path("data/processed/windows.parquet")
STYLE_MODEL = Path("artifacts/eval/style_classifier.pkl")
RARE_SONGS = 1  # a run only this many training songs contain is a distinctive one


# --------------------------------------------------------------------------------------
# Calibration


@torch.no_grad()
def chord_surprisals(checkpoint: Path, limit: int = 20_000) -> np.ndarray:
    """Surprisal (nats) of every real chord in validation windows under the model."""
    from ml.model.sample import Generator

    gen = Generator.load(
        checkpoint, torch.device("mps" if torch.backends.mps.is_available() else "cpu")
    )
    va = Split.load(OUT / "valid.npz")
    v = gen.vocab
    rng = np.random.default_rng(0)
    idx = rng.choice(len(va), size=min(limit, len(va)), replace=False)
    out: list[float] = []
    for s in range(0, len(idx), 256):
        rows = []
        for i in idx[s : s + 256]:
            prefix = [v.id("BOS"), *va.controls[i].tolist(), v.id("SEP")]
            a, b = va.offsets[i], va.offsets[i + 1]
            rows.append(
                (prefix + va.tokens[a:b].tolist(), len(prefix), int(va.tokens_per_chord[i]))
            )
        width = max(len(r) for r, _, _ in rows)
        x = torch.full((len(rows), width), v.id("PAD"), dtype=torch.long)
        for r, (toks, _, _) in enumerate(rows):
            x[r, : len(toks)] = torch.tensor(toks)
        logits, _ = gen.model(x.to(gen.device))
        logp = torch.log_softmax(logits.float(), dim=-1).cpu()
        for r, (toks, plen, k) in enumerate(rows):
            t = torch.tensor(toks[plen:])
            lp = logp[r, plen - 1 : len(toks) - 1].gather(1, t[:, None]).squeeze(1)
            for c in range(0, len(t), k):
                out.append(-float(lp[c : c + 4].sum()))  # DEG QUAL EXT BASS (not DUR)
    return np.array(out)


def calibrate(checkpoint: Path) -> dict[str, object]:
    s = chord_surprisals(checkpoint)
    t = pq.read_table(
        DATA, columns=["chords", "mode", "cplx", "split"], filters=[("split", "=", "train")]
    )
    rng = np.random.default_rng(0)
    take = rng.choice(t.num_rows, size=min(200_000, t.num_rows), replace=False)
    chords = t.column("chords").take(take).to_pylist()
    modes = t.column("mode").take(take).to_pylist()
    buckets = t.column("cplx").take(take).to_pylist()
    by_bucket: dict[int, list[float]] = {b: [] for b in range(1, 6)}
    repeats: dict[int, list[bool]] = {n: [] for n in range(17)}
    for c, m, b in zip(chords, modes, buckets, strict=True):
        decoded = decode_chords(c)
        by_bucket[int(b)].append(window_complexity(decoded, Mode(m)))
        if len(decoded) <= 16:
            repeats[len(decoded)].append(cycle_period(decoded) < len(decoded))
    cfg = json.loads(CONFIG.read_text())
    cfg["surprise"] = {
        "band_low": round(float(np.percentile(s, 80)), 3),
        "band_high": round(float(np.percentile(s, 97)), 3),
        "resolution_median": round(float(np.median(s)), 3),
        "note": f"80th/97th percentiles and median of {len(s):,} validation chords, {checkpoint}",
    }
    cfg["complexity_targets"] = [round(float(np.median(by_bucket[b])), 3) for b in range(1, 6)]
    # Share of real progressions of each length that repeat a shorter cycle exactly. The
    # composer keeps its picks at this rate; the reranker alone over-picks repeats, whose
    # likelihood is high because a copy is easy to predict.
    cfg["repeat_rate"] = [round(float(np.mean(repeats[n])), 4) if repeats[n] else 0.0
                          for n in range(17)]  # fmt: skip
    CONFIG.write_text(json.dumps(cfg, indent=1) + "\n")
    return {
        "surprise": cfg["surprise"],
        "complexity_targets": cfg["complexity_targets"],
        "repeat_rate": cfg["repeat_rate"],
    }


# --------------------------------------------------------------------------------------
# Style classifier (for the style-accuracy metric)


def style_features(chords: list[Chord]) -> dict[str, float]:
    f: Counter[str] = Counter()
    length = len(chords) / 16
    keys = [f"{c.degree}{c.quality.value}{'+'.join(e.value for e in c.extensions)}" for c in chords]
    for k in keys:
        f["u:" + k] += 1
    for a, b in itertools.pairwise(keys):
        f["b:" + a + ">" + b] += 1
    return {**{k: float(v) for k, v in f.items()}, "len": length}


STYLES_EVAL = ("jazz", "pop", "gospel")  # the three styles the spec targets (3-way)


def train_style_classifier() -> dict[str, float]:
    t = pq.read_table(DATA, columns=["chords", "style", "split"])
    rng = np.random.default_rng(1)
    rows: dict[str, list[tuple[str, str]]] = {"train": [], "test": []}
    for c, st, sp in zip(
        t.column("chords").to_pylist(),
        t.column("style").to_pylist(),
        t.column("split").to_pylist(),
        strict=True,
    ):
        if st in STYLES_EVAL and sp in rows:
            rows[sp].append((c, st))
    for sp in rows:  # balance the styles: at most `cap` windows each
        by: dict[str, list[tuple[str, str]]] = {}
        for c, st in rows[sp]:
            by.setdefault(st, []).append((c, st))
        cap = 12_000 if sp == "train" else 1_000
        balanced: list[tuple[str, str]] = []
        for items in by.values():
            balanced += [items[i] for i in rng.permutation(len(items))[:cap]]
        rows[sp] = balanced
    vec = DictVectorizer()
    xtr = vec.fit_transform([style_features(decode_chords(c)) for c, _ in rows["train"]])
    ytr = [s for _, s in rows["train"]]
    clf = LogisticRegression(max_iter=2000, C=2.0)
    clf.fit(xtr, ytr)
    xte = vec.transform([style_features(decode_chords(c)) for c, _ in rows["test"]])
    yte = np.array([s for _, s in rows["test"]])
    pred = clf.predict(xte)
    STYLE_MODEL.parent.mkdir(parents=True, exist_ok=True)
    with open(STYLE_MODEL, "wb") as f:
        pickle.dump((vec, clf), f)
    real = {s: float((pred[yte == s] == s).mean()) for s in ("jazz", "pop", "gospel")}
    # Accuracy on real held-out windows: the ceiling the generated-style metric is read against.
    STYLE_MODEL.with_suffix(".json").write_text(json.dumps({"heldout_accuracy": real}, indent=1))
    return real


def heldout_memorisation(
    index: CorpusIndex, hashes: npt.NDArray[np.uint64], songs: npt.NDArray[np.int32], n: int = 4000
) -> dict[str, float]:
    """The memorisation measures on real 8-chord test windows (songs the model never saw)."""
    t = pq.read_table(DATA, columns=["chords", "length", "split"], filters=[("split", "=", "test")])
    lengths = t.column("length").to_pylist()
    eight = [i for i, n_ in enumerate(lengths) if n_ == 8]
    take = np.random.default_rng(0).choice(eight, size=min(n, len(eight)), replace=False)
    texts = t.column("chords").take(take).to_pylist()
    progs = [decode_chords(c) for c in texts]
    rare = [0 < rarest_copy(p, hashes, songs) <= RARE_SONGS for p in progs]
    return {
        "memorisation_rate": float(np.mean([index.memorised(p) for p in progs])),
        "memorisation_rare_rate": float(np.mean(rare)),
        "windows": float(len(progs)),
    }


# --------------------------------------------------------------------------------------
# Metrics over generated progressions


def metrics(checkpoint: Path, per_setting: int = 200) -> dict[str, object]:
    comp = load_composer(checkpoint)
    out: dict[str, object] = {"checkpoint": str(checkpoint), "per_setting": per_setting}
    seed = 0

    def run(**kw: object) -> list[tuple[list[Chord], list[float], Request, list[int]]]:
        nonlocal seed
        res = []
        for _ in range(per_setting):
            seed += 1
            req = Request(seed=seed, **kw)  # type: ignore[arg-type]
            r = comp.compose(req)
            res.append(
                (r.best.candidate.chords, r.best.candidate.chord_logprobs, req, r.twist_positions)
            )
        comp.history.clear()
        return res

    # Complexity monotonicity.
    means = []
    all_samples: list[list[Chord]] = []
    for c in range(1, 6):
        rs = run(length=8, complexity=float(c), mode=Mode.MAJOR)
        means.append(float(np.mean([window_complexity(ch, Mode.MAJOR) for ch, _, _, _ in rs])))
        all_samples += [ch for ch, _, _, _ in rs]
    out["complexity_means"] = means
    out["complexity_monotonic"] = all(b > a for a, b in itertools.pairwise(means))
    # Surprise calibration: high-surprisal chords (>= band low) vs the twist budget.
    band_low = json.loads(CONFIG.read_text())["surprise"]["band_low"]
    calib = {}
    for s in (0.0, 0.25, 0.5, 0.75, 1.0):
        rs = run(length=8, complexity=3.0, surprise=s)
        high = np.mean([sum(1 for lp in lps if -lp >= band_low) for _, lps, _, _ in rs])
        budget = np.mean([len(tw) for _, _, _, tw in rs])
        calib[str(s)] = {
            "high_surprisal_mean": float(high),
            "budget_mean": float(budget),
            "within_0.5": bool(abs(high - budget) <= 0.5),
        }
    out["surprise_calibration"] = calib
    # Loop closure.
    rs = run(length=8, complexity=3.0, loop=True)
    out["loop_closure_rate"] = float(np.mean([loops(ch) for ch, _, _, _ in rs]))
    # Memorisation (6+ chord runs copied from training) on 8-chord outputs, read against the
    # same measures on real held-out songs (ADR 0020): any shared run, and a run that only
    # RARE_SONGS training song(s) contain (a distinctive one).
    memo = [comp.index.memorised(ch) for ch in all_samples] if comp.index else []
    out["memorisation_rate"] = float(np.mean(memo)) if memo else None
    heldout: dict[str, object] = {}
    if comp.index and (INDEX / "run_songs.npz").exists():
        hashes, songs = load_run_songs(INDEX)
        rare = [0 < rarest_copy(ch, hashes, songs) <= RARE_SONGS for ch in all_samples]
        out["memorisation_rare_rate"] = float(np.mean(rare))
        heldout.update(heldout_memorisation(comp.index, hashes, songs))
    # Distinct-n over all samples.
    for n in (2, 3):
        grams = [
            tuple((c.degree, c.quality, c.extensions, c.bass) for c in ch[i : i + n])
            for ch in all_samples
            for i in range(len(ch) - n + 1)
        ]
        out[f"distinct_{n}"] = len(set(grams)) / max(len(grams), 1)
    out["markov_distinct"] = markov_distinct(len(all_samples))
    # Style accuracy of generated progressions.
    if STYLE_MODEL.exists():
        with open(STYLE_MODEL, "rb") as f:
            vec, clf = pickle.load(f)
        acc = {}
        for st in ("jazz", "pop", "gospel"):
            rs = run(length=8, style=Style(st), complexity=None)
            pred = clf.predict(vec.transform([style_features(ch) for ch, _, _, _ in rs]))
            acc[st] = float(np.mean(pred == st))
        out["style_accuracy"] = acc
        card = STYLE_MODEL.with_suffix(".json")
        if card.exists():
            heldout["style_accuracy"] = json.loads(card.read_text())["heldout_accuracy"]
    out["heldout"] = heldout
    # Latency (PyTorch on this machine; the device measures its own C++ inference in M7).
    times = []
    for i in range(40):
        t0 = time.perf_counter()
        comp.compose(Request(length=8, complexity=3.0, seed=10_000 + i))
        times.append((time.perf_counter() - t0) * 1000)
    out["latency_ms_p50_p95"] = [
        float(np.percentile(times[5:], 50)),
        float(np.percentile(times[5:], 95)),
    ]
    REPORT.mkdir(parents=True, exist_ok=True)
    (REPORT / "m4.json").write_text(json.dumps(out, indent=1))
    return out


def markov_distinct(n_samples: int) -> dict[str, float]:
    from ml.baseline.markov import MODEL_PATH, generate

    with open(MODEL_PATH, "rb") as f:
        model = pickle.load(f)
    samples = [generate(model, 8, seed=i, cplx=1 + i % 5) for i in range(n_samples)]
    res = {}
    for n in (2, 3):
        grams = [
            tuple((c.degree, c.quality, c.extensions, c.bass) for c in ch[i : i + n])
            for ch in samples
            for i in range(len(ch) - n + 1)
        ]
        res[f"distinct_{n}"] = len(set(grams)) / max(len(grams), 1)
    return res


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("cmd", choices=["calibrate", "style", "metrics"])
    ap.add_argument("--checkpoint", type=Path, default=CHECKPOINT)
    ap.add_argument("--per-setting", type=int, default=200)
    args = ap.parse_args(argv)
    if args.cmd == "calibrate":
        print(json.dumps(calibrate(args.checkpoint), indent=1))
    elif args.cmd == "style":
        print(json.dumps(train_style_classifier(), indent=1))
    else:
        print(json.dumps(metrics(args.checkpoint, args.per_setting), indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
