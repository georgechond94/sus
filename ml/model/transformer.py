"""Decoder-only harmony transformer (docs/DESIGN.md "Transformer model").

Pre-norm blocks (RMSNorm), rotary position embeddings, SwiGLU feed-forward, tied input/output
embeddings. `forward` accepts an optional KV cache so sampling can prefill the prompt once and
then decode one token at a time; the same split is exported to ONNX (prefill and decode).
"""

from __future__ import annotations

import math
from dataclasses import asdict, dataclass

import torch
import torch.nn.functional as F
from torch import Tensor, nn


@dataclass(frozen=True)
class ModelConfig:
    vocab_size: int
    n_layers: int = 6
    d_model: int = 384
    n_heads: int = 6
    context: int = 128
    dropout: float = 0.1
    rope_base: float = 10_000.0

    @property
    def d_head(self) -> int:
        return self.d_model // self.n_heads

    @property
    def d_ff(self) -> int:
        # SwiGLU with three matrices: 2/3 of 4x keeps the parameter count of a 4x GELU MLP.
        return int(2 * 4 * self.d_model / 3 + 63) // 64 * 64

    def to_json(self) -> dict[str, object]:
        return asdict(self)


class RMSNorm(nn.Module):
    def __init__(self, dim: int, eps: float = 1e-6) -> None:
        super().__init__()
        self.eps = eps
        self.weight = nn.Parameter(torch.ones(dim))

    def forward(self, x: Tensor) -> Tensor:
        return F.rms_norm(x, (x.shape[-1],), self.weight, self.eps)


def rope_tables(cfg: ModelConfig, device: torch.device | None = None) -> tuple[Tensor, Tensor]:
    half = cfg.d_head // 2
    inv = 1.0 / (cfg.rope_base ** (torch.arange(half, device=device, dtype=torch.float32) / half))
    t = torch.arange(cfg.context, device=device, dtype=torch.float32)
    freqs = torch.outer(t, inv)  # (context, half)
    return freqs.cos(), freqs.sin()


def apply_rope(x: Tensor, cos: Tensor, sin: Tensor) -> Tensor:
    """x: (B, H, T, D); cos/sin: (T, D/2). Rotates pairs (x[..., :D/2], x[..., D/2:])."""
    d = x.shape[-1] // 2
    x1, x2 = x[..., :d], x[..., d:]
    return torch.cat([x1 * cos - x2 * sin, x1 * sin + x2 * cos], dim=-1)


class Attention(nn.Module):
    def __init__(self, cfg: ModelConfig) -> None:
        super().__init__()
        self.cfg = cfg
        self.qkv = nn.Linear(cfg.d_model, 3 * cfg.d_model, bias=False)
        self.out = nn.Linear(cfg.d_model, cfg.d_model, bias=False)
        self.dropout = cfg.dropout

    def forward(
        self,
        x: Tensor,
        cos: Tensor,
        sin: Tensor,
        mask: Tensor | None,
        past: tuple[Tensor, Tensor] | None,
    ) -> tuple[Tensor, tuple[Tensor, Tensor]]:
        b, t, _ = x.shape
        h, d = self.cfg.n_heads, self.cfg.d_head
        q, k, v = self.qkv(x).view(b, t, 3, h, d).permute(2, 0, 3, 1, 4)
        q, k = apply_rope(q, cos, sin), apply_rope(k, cos, sin)
        if past is not None:
            k = torch.cat([past[0], k], dim=2)
            v = torch.cat([past[1], v], dim=2)
        y = F.scaled_dot_product_attention(
            q,
            k,
            v,
            attn_mask=mask,
            dropout_p=self.dropout if self.training else 0.0,
            is_causal=mask is None and past is None,
        )
        y = y.transpose(1, 2).reshape(b, t, h * d)
        return self.out(y), (k, v)


class Block(nn.Module):
    def __init__(self, cfg: ModelConfig) -> None:
        super().__init__()
        self.n1 = RMSNorm(cfg.d_model)
        self.attn = Attention(cfg)
        self.n2 = RMSNorm(cfg.d_model)
        self.w_gate = nn.Linear(cfg.d_model, cfg.d_ff, bias=False)
        self.w_up = nn.Linear(cfg.d_model, cfg.d_ff, bias=False)
        self.w_down = nn.Linear(cfg.d_ff, cfg.d_model, bias=False)
        self.drop = nn.Dropout(cfg.dropout)

    def forward(
        self,
        x: Tensor,
        cos: Tensor,
        sin: Tensor,
        mask: Tensor | None,
        past: tuple[Tensor, Tensor] | None,
    ) -> tuple[Tensor, tuple[Tensor, Tensor]]:
        a, kv = self.attn(self.n1(x), cos, sin, mask, past)
        x = x + self.drop(a)
        hdn = self.n2(x)
        x = x + self.drop(self.w_down(F.silu(self.w_gate(hdn)) * self.w_up(hdn)))
        return x, kv


class HarmonyTransformer(nn.Module):
    rope_cos: Tensor
    rope_sin: Tensor

    def __init__(self, cfg: ModelConfig) -> None:
        super().__init__()
        self.cfg = cfg
        self.embed = nn.Embedding(cfg.vocab_size, cfg.d_model)
        self.blocks = nn.ModuleList(Block(cfg) for _ in range(cfg.n_layers))
        self.norm = RMSNorm(cfg.d_model)
        cos, sin = rope_tables(cfg)
        self.register_buffer("rope_cos", cos, persistent=False)
        self.register_buffer("rope_sin", sin, persistent=False)
        self.apply(self._init)
        for name, p in self.named_parameters():
            if name.endswith(("out.weight", "w_down.weight")):  # scaled residual init
                nn.init.normal_(p, std=0.02 / math.sqrt(2 * cfg.n_layers))

    @staticmethod
    def _init(m: nn.Module) -> None:
        if isinstance(m, (nn.Linear, nn.Embedding)):
            nn.init.normal_(m.weight, std=0.02)

    def num_params(self) -> int:
        return sum(p.numel() for p in self.parameters())

    def forward(
        self,
        tokens: Tensor,
        past: list[tuple[Tensor, Tensor]] | None = None,
        key_padding: Tensor | None = None,
    ) -> tuple[Tensor, list[tuple[Tensor, Tensor]]]:
        """tokens (B, T) -> logits (B, T, V) and the updated KV cache.

        `key_padding` (B, T_total) is True for real tokens; left padding in batched prompts.
        """
        _b, t = tokens.shape
        offset = 0 if past is None else past[0][0].shape[2]
        cos = self.rope_cos[offset : offset + t]
        sin = self.rope_sin[offset : offset + t]
        total = offset + t
        mask: Tensor | None = None  # None + no cache: fused causal attention (training)
        if past is not None or key_padding is not None:
            causal = torch.ones(t, total, dtype=torch.bool, device=tokens.device).tril(offset)
            mask = causal[None, None]
            if key_padding is not None:
                mask = mask & key_padding[:, None, None, :total]
        x = self.embed(tokens)
        new_past: list[tuple[Tensor, Tensor]] = []
        for i, blk in enumerate(self.blocks):
            x, kv = blk(x, cos, sin, mask, None if past is None else past[i])
            new_past.append(kv)
        logits = self.norm(x) @ self.embed.weight.T
        return logits, new_past
