from __future__ import annotations

import torch

from ml.model.transformer import HarmonyTransformer, ModelConfig


def _model(**kw: int) -> HarmonyTransformer:
    torch.manual_seed(0)
    cfg = ModelConfig(
        vocab_size=150, n_layers=2, d_model=64, n_heads=4, context=64, dropout=0.0, **kw
    )
    return HarmonyTransformer(cfg).eval()


def test_default_size_is_about_ten_million_parameters() -> None:
    m = HarmonyTransformer(ModelConfig(vocab_size=200))
    assert 8e6 < m.num_params() < 14e6


def test_kv_cache_matches_full_forward() -> None:
    m = _model()
    x = torch.randint(0, 150, (2, 20))
    full, _ = m(x)
    logits, past = m(x[:, :12])
    steps = [logits]
    for i in range(12, 20):
        step, past = m(x[:, i : i + 1], past)
        steps.append(step)
    cached = torch.cat(steps, dim=1)
    assert torch.allclose(full, cached, atol=1e-5)


def test_left_padding_does_not_change_real_positions() -> None:
    m = _model()
    x = torch.randint(3, 150, (1, 10))
    ref, _ = m(x)
    padded = torch.cat([torch.zeros(1, 4, dtype=torch.long), x], dim=1)
    keep = torch.cat([torch.zeros(1, 4, dtype=torch.bool), torch.ones(1, 10, dtype=torch.bool)], 1)
    out, _ = m(padded, key_padding=keep)
    assert torch.allclose(ref, out[:, 4:], atol=1e-5)


def test_causality() -> None:
    m = _model()
    x = torch.randint(0, 150, (1, 16))
    y = x.clone()
    y[0, 10:] = (y[0, 10:] + 1) % 150
    a, _ = m(x)
    b, _ = m(y)
    assert torch.allclose(a[:, :10], b[:, :10], atol=1e-6)
