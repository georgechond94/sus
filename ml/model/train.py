"""Train the harmony transformer (docs/DESIGN.md "Training setup").

    uv run python -m ml.model.train --run base --sample 0.01 --steps 300   # 1% smoke run
    uv run python -m ml.model.train --run base                              # full run

AdamW (lr 3e-4, cosine decay, 2k warmup), ~64k-token batches, mixed next-token (60%) and
infilling (40%) objectives, early stopping on validation infilling loss. Logs to TensorBoard
(runs/<run>); checkpoints + model_card.json go to artifacts/model/<run>/.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import subprocess
import time
from dataclasses import asdict, dataclass
from pathlib import Path

import numpy as np
import torch
from torch.utils.tensorboard import SummaryWriter

from ml.model.data import DATA, OUT, Batcher, Split
from ml.model.tokenizer import Vocab
from ml.model.transformer import HarmonyTransformer, ModelConfig


@dataclass
class TrainConfig:
    run: str = "base"
    steps: int = 30_000
    batch_tokens: int = 64_000
    micro_batch: int = 128  # windows per forward pass; gradients accumulate to batch_tokens
    bf16: bool = True
    lr: float = 3e-4
    min_lr: float = 3e-5
    warmup: int = 2_000
    weight_decay: float = 0.1
    eval_every: int = 1_000
    eval_windows: int = 4_096
    patience: int = 6  # evals without improvement on infilling loss
    seed: int = 0
    sample: float = 1.0  # fraction of training windows (smoke runs)
    n_layers: int = 6
    d_model: int = 384
    n_heads: int = 6
    dropout: float = 0.1


def device() -> torch.device:
    if torch.cuda.is_available():
        return torch.device("cuda")
    if torch.backends.mps.is_available():
        return torch.device("mps")
    return torch.device("cpu")


def lr_at(step: int, cfg: TrainConfig) -> float:
    if step < cfg.warmup:
        return cfg.lr * (step + 1) / cfg.warmup
    progress = min(1.0, (step - cfg.warmup) / max(1, cfg.steps - cfg.warmup))
    return cfg.min_lr + 0.5 * (cfg.lr - cfg.min_lr) * (1 + math.cos(math.pi * progress))


def file_hash(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()[:16]


def git_commit() -> str:
    try:
        return subprocess.run(
            ["git", "rev-parse", "--short", "HEAD"], capture_output=True, text=True, check=True
        ).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


@torch.no_grad()
def evaluate(
    model: HarmonyTransformer,
    batcher: Batcher,
    idx: np.ndarray,
    dev: torch.device,
    infill: bool,
    batch: int = 512,
) -> float:
    """Mean token loss on the scored part, fixed examples (deterministic dropout-free controls)."""
    model.eval()
    rng_state = batcher.rng.bit_generator.state
    batcher.rng = np.random.default_rng(1234)  # same spans/controls every eval
    total, count = 0.0, 0
    for i in range(0, len(idx), batch):
        b = batcher.batch(idx[i : i + batch], infill_share=1.0 if infill else 0.0)
        x = torch.from_numpy(b.tokens).to(dev)
        y = torch.from_numpy(b.targets).to(dev)
        with torch.autocast(dev.type, dtype=torch.bfloat16, enabled=dev.type != "cpu"):
            logits, _ = model(x)
        loss = torch.nn.functional.cross_entropy(
            logits.float().flatten(0, 1), y.flatten(), reduction="sum", ignore_index=-100
        )
        total += float(loss)
        count += int((y != -100).sum())
    batcher.rng.bit_generator.state = rng_state
    model.train()
    return total / count


def train(cfg: TrainConfig) -> dict[str, object]:
    torch.manual_seed(cfg.seed)
    rng = np.random.default_rng(cfg.seed)
    vocab = Vocab.from_json(json.loads((OUT / "vocab.json").read_text()))
    tr = Split.load(OUT / "train.npz")
    va = Split.load(OUT / "valid.npz")
    if cfg.sample < 1.0:  # smoke run: keep a random subset of training windows
        keep = rng.random(len(tr)) < cfg.sample
        tr.weight = np.where(keep, tr.weight, 0).astype(np.float32)
    dev = device()
    mcfg = ModelConfig(
        vocab_size=len(vocab),
        n_layers=cfg.n_layers,
        d_model=cfg.d_model,
        n_heads=cfg.n_heads,
        dropout=cfg.dropout,
    )
    model = HarmonyTransformer(mcfg).to(dev)
    decay = [p for n, p in model.named_parameters() if p.ndim >= 2]
    no_decay = [p for n, p in model.named_parameters() if p.ndim < 2]
    opt = torch.optim.AdamW(
        [
            {"params": decay, "weight_decay": cfg.weight_decay},
            {"params": no_decay, "weight_decay": 0.0},
        ],
        lr=cfg.lr,
        betas=(0.9, 0.95),
    )
    train_b = Batcher(vocab, tr, rng)
    val_b = Batcher(vocab, va, np.random.default_rng(1234))
    val_idx = np.random.default_rng(7).choice(
        len(va), size=min(cfg.eval_windows, len(va)), replace=False
    )
    out = Path("artifacts/model") / cfg.run
    out.mkdir(parents=True, exist_ok=True)
    writer = SummaryWriter(f"runs/{cfg.run}")
    # Average tokens per window ~ 4.4 per chord x 6 chords + 9 -> about 35; size batches by tokens.
    mean_len = float((tr.offsets[1:] - tr.offsets[:-1]).mean()) + 10
    batch_size = max(16, int(cfg.batch_tokens / mean_len))
    accum = max(1, round(batch_size / cfg.micro_batch))
    print(
        f"{model.num_params() / 1e6:.2f}M params on {dev}; batch {batch_size} windows "
        f"(~{batch_size * mean_len:,.0f} tokens); {len(tr):,} train windows"
    )
    best, bad, history = float("inf"), 0, []
    t0 = time.time()
    tokens_seen = 0
    for step in range(cfg.steps):
        for g in opt.param_groups:
            g["lr"] = lr_at(step, cfg)
        opt.zero_grad(set_to_none=True)
        idx = train_b.sample_indices(cfg.micro_batch * accum)
        # Sort the step's windows by length so each micro-batch pads little.
        idx = idx[np.argsort(tr.offsets[idx + 1] - tr.offsets[idx], kind="stable")]
        # Token-weighted accumulation: each micro-batch adds its summed loss / total tokens.
        batches = [
            train_b.batch(idx[i : i + cfg.micro_batch]) for i in range(0, len(idx), cfg.micro_batch)
        ]
        n_scored = sum(int((bb.targets != -100).sum()) for bb in batches)
        loss_sum = 0.0
        for bb in batches:
            x = torch.from_numpy(bb.tokens).to(dev)
            y = torch.from_numpy(bb.targets).to(dev)
            with torch.autocast(dev.type, dtype=torch.bfloat16, enabled=cfg.bf16):
                logits, _ = model(x)
            part = torch.nn.functional.cross_entropy(
                logits.float().flatten(0, 1), y.flatten(), ignore_index=-100, reduction="sum"
            )
            (part / n_scored).backward()
            loss_sum += float(part.detach())
            tokens_seen += int(x.numel())
        loss = torch.tensor(loss_sum / n_scored)
        torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
        opt.step()
        if step % 50 == 0:
            writer.add_scalar("train/loss", float(loss), step)
            writer.add_scalar("train/lr", lr_at(step, cfg), step)
        if step % cfg.eval_every == 0 or step == cfg.steps - 1:
            if dev.type == "mps":
                torch.mps.empty_cache()
            nt = evaluate(model, val_b, val_idx, dev, infill=False)
            fi = evaluate(model, val_b, val_idx, dev, infill=True)
            el = time.time() - t0
            writer.add_scalar("valid/next_token_loss", nt, step)
            writer.add_scalar("valid/infill_loss", fi, step)
            history.append({"step": step, "valid_next": nt, "valid_infill": fi, "minutes": el / 60})
            print(
                f"step {step:6d}  loss {float(loss):.3f}  valid next {nt:.4f}  infill {fi:.4f}  "
                f"{tokens_seen / el:,.0f} tok/s  {el / 60:.1f} min",
                flush=True,
            )
            if fi < best - 1e-4:
                best, bad = fi, 0
                save(model, mcfg, cfg, vocab, out / "best.pt", history)
            else:
                bad += 1
                if bad >= cfg.patience:
                    print(f"early stop at step {step} (best infill {best:.4f})")
                    break
    save(model, mcfg, cfg, vocab, out / "last.pt", history)
    writer.close()
    return {"best_valid_infill": best, "history": history}


def save(
    model: HarmonyTransformer,
    mcfg: ModelConfig,
    cfg: TrainConfig,
    vocab: Vocab,
    path: Path,
    history: list[dict[str, float]],
) -> None:
    torch.save(
        {
            "model": model.state_dict(),
            "config": mcfg.to_json(),
            "train": asdict(cfg),
            "vocab": vocab.to_json(),
        },
        path,
    )
    card = {
        "run": cfg.run,
        "checkpoint": path.name,
        "params": model.num_params(),
        "model_config": mcfg.to_json(),
        "train_config": asdict(cfg),
        "vocab_hash": vocab.hash,
        "data_hash": file_hash(DATA),
        "git_commit": git_commit(),
        "history": history,
        "saved": time.strftime("%Y-%m-%d %H:%M"),
    }
    (path.parent / "model_card.json").write_text(json.dumps(card, indent=1))


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    for f, default in asdict(TrainConfig()).items():
        ap.add_argument(f"--{f.replace('_', '-')}", type=type(default), default=default)
    args = ap.parse_args(argv)
    cfg = TrainConfig(**{k: getattr(args, k) for k in asdict(TrainConfig())})
    result = train(cfg)
    print(json.dumps({"best_valid_infill": result["best_valid_infill"]}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
