"""Batched, grammar-constrained sampling from the harmony transformer.

One call decodes `num` candidates in parallel with a KV cache. A grammar mask makes malformed
chords impossible (DEG -> QUAL -> EXT -> BASS [-> DUR]) and enforces the chord count exactly.
Locks use the infilling format: locked chords stay in the prompt, each run of unlocked chords
becomes MASK_k, and the model writes the spans after the second SEP, each forced to its
original length. Classifier-free guidance (style strength) decodes an unconditioned prompt
alongside: logits = uncond + g * (cond - uncond).

Surprise (M4) works per chord: "twist" positions are sampled hotter (twist_temperature, no
nucleus cut); whether a twist landed in the target surprisal band is judged afterwards on the
whole chord's log-probability (ml/model/controls.py).
"""

from __future__ import annotations

import functools
import json
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
import torch

from ml.core.chord import Chord
from ml.core.controls import Controls
from ml.model.data import Grammar
from ml.model.tokenizer import DURATIONS, EOS, SEP, Tokenizer, Vocab
from ml.model.transformer import HarmonyTransformer, ModelConfig

# Decoder states (rows of the mask table).
EXPECT_DEG, AFTER_DEG, AFTER_QUAL, AFTER_EXT, AFTER_BASS, MUST_EOS, DONE = range(7)
MARKER = 7  # MARKER + k: the next token must be MASK_k


@dataclass
class Candidate:
    chords: list[Chord]
    chord_logprobs: list[float]  # log p of each generated chord (sum over its tokens), nats
    twist: list[bool] = field(default_factory=list)

    @property
    def logprob(self) -> float:
        return float(sum(self.chord_logprobs))


@dataclass
class SampleParams:
    num: int = 64
    temperature: float = 0.9
    top_p: float = 0.9
    guidance: float = 1.0  # style strength; 1.0 = no guidance
    with_durations: bool = False
    # Allowed sums (in 16ths) of the *generated* chords' durations, e.g. {64} for 4 bars of
    # 4/4. Each DUR choice is masked so that some allowed total stays reachable, so loops
    # always close on a bar line. None: durations unconstrained (or not generated).
    duration_totals: frozenset[int] | None = None
    # Shortest generated chord (16ths). The total constraint alone only keeps the bars
    # *fillable*: without a floor the model can spend the bars early and crush the last
    # chords into 16ths. The composer sets a beat (4) whenever the bars allow it.
    min_duration: int = 1
    twist_positions: frozenset[int] = frozenset()  # chord indices sampled as twists
    twist_temperature: float = 1.4


@functools.cache
def reach_for(min_duration: int) -> tuple[frozenset[int], ...]:
    """reach[m]: every total that m durations (each >= min_duration) can add up to."""
    ds = [d for d in DURATIONS if d >= min_duration]
    reach: list[frozenset[int]] = [frozenset({0})]
    for _ in range(16):
        reach.append(frozenset(a + d for a in reach[-1] for d in ds))
    return tuple(reach)


class Generator:
    def __init__(self, model: HarmonyTransformer, vocab: Vocab, device: torch.device) -> None:
        self.model = model.eval().to(device)
        self.vocab = vocab
        self.tok = Tokenizer(vocab)
        self.device = device
        self.eos = vocab.id(EOS)
        self.sep = vocab.id(SEP)
        self.mask_ids = [vocab.id(f"MASK_{k}") for k in range(16)]
        g = Grammar(vocab)
        v = len(vocab)
        table = np.zeros((MARKER + 16, v), dtype=bool)
        table[EXPECT_DEG] = g.deg
        table[AFTER_DEG] = g.qual
        table[AFTER_DEG, g.qual_power] = False  # power chords stay data, never generated
        table[AFTER_QUAL] = g.ext
        table[AFTER_EXT] = g.bass
        table[AFTER_BASS] = g.dur
        table[MUST_EOS, self.eos] = True
        table[DONE, self.eos] = True
        for k in range(16):
            table[MARKER + k, self.mask_ids[k]] = True
        self.table = torch.from_numpy(table)
        self.deg_ids = torch.from_numpy(np.flatnonzero(g.deg))
        self.dur_ids = [vocab.id(f"DUR_{d}") for d in DURATIONS]
        self.dur_of = dict(zip(self.dur_ids, DURATIONS, strict=True))
        self.reach_for = reach_for
        self.reach = reach_for(1)

    @staticmethod
    def load(path: Path, device: torch.device) -> Generator:
        ckpt = torch.load(path, map_location="cpu", weights_only=False)
        model = HarmonyTransformer(ModelConfig(**ckpt["config"]))
        model.load_state_dict(ckpt["model"])
        vocab = Vocab.from_json(ckpt["vocab"])
        return Generator(model, vocab, device)

    # ----------------------------------------------------------------------------------

    def _prefix(self, controls: Controls) -> list[int]:
        return self.vocab.ids(self.tok.control_tokens(controls))

    @torch.no_grad()
    def generate(
        self,
        controls: Controls,
        n: int,
        seed: int,
        params: SampleParams | None = None,
        uncond: Controls | None = None,
    ) -> list[Candidate]:
        p = params or SampleParams()
        prompt = self._prefix(controls)
        uprompt = self._prefix(uncond) if uncond is not None else None
        return self._decode(prompt, uprompt, [n], seed, p, infill=False)

    @torch.no_grad()
    def infill(
        self,
        controls: Controls,
        chords: list[Chord],
        locked: list[bool],
        seed: int,
        params: SampleParams | None = None,
        uncond: Controls | None = None,
    ) -> list[Candidate]:
        """Regenerate the unlocked chords; locked chords are kept exactly."""
        p = params or SampleParams()
        body: list[int] = []
        spans: list[int] = []
        i = 0
        while i < len(chords):
            if locked[i]:
                body += self.vocab.ids(self.tok.chord_tokens(chords[i], p.with_durations))
                i += 1
                continue
            j = i
            while j < len(chords) and not locked[j]:
                j += 1
            body.append(self.mask_ids[len(spans)])
            spans.append(j - i)
            i = j
        if not spans:
            return [Candidate(list(chords), [0.0] * len(chords))]
        prompt = self._prefix(controls) + body + [self.sep]
        uprompt = self._prefix(uncond) + body + [self.sep] if uncond is not None else None
        out = []
        for c in self._decode(prompt, uprompt, spans, seed, p, infill=True):
            merged, lps = [], []
            gen_iter = iter(zip(c.chords, c.chord_logprobs, strict=True))
            for i, lk in enumerate(locked):
                if lk:
                    merged.append(chords[i])
                    lps.append(0.0)
                else:
                    ch, lp = next(gen_iter)
                    merged.append(ch)
                    lps.append(lp)
            out.append(Candidate(merged, lps, [not lk for lk in locked]))
        return out

    # ----------------------------------------------------------------------------------

    def _decode(
        self,
        prompt: list[int],
        uprompt: list[int] | None,
        spans: list[int],
        seed: int,
        p: SampleParams,
        infill: bool,
    ) -> list[Candidate]:
        gen = torch.Generator(device="cpu").manual_seed(seed)
        b, dev = p.num, self.device
        guided = uprompt is not None and p.guidance != 1.0
        logits, past = self.model(torch.tensor([prompt] * b, device=dev))
        last = logits[:, -1].float().cpu()
        if guided:
            assert uprompt is not None
            ulogits, upast = self.model(torch.tensor([uprompt] * b, device=dev))
            ulast = ulogits[:, -1].float().cpu()
        total = sum(spans)
        per_chord = 5 if p.with_durations else 4
        totals = p.duration_totals if p.with_durations else None
        reach = self.reach_for(p.min_duration)
        if totals is not None and not any(t in reach[total] for t in totals):
            raise ValueError(f"no way to fill {sorted(totals)} sixteenths with {total} chords")
        used = np.zeros(b, dtype=np.int64)  # sum of generated durations so far
        state = np.full(b, MARKER if infill else EXPECT_DEG, dtype=np.int64)
        span_idx = np.zeros(b, dtype=np.int64)
        in_span = np.zeros(b, dtype=np.int64)
        cur: list[list[int]] = [[] for _ in range(b)]
        lp_cur = np.zeros(b)
        chords: list[list[list[int]]] = [[] for _ in range(b)]
        lps: list[list[float]] = [[] for _ in range(b)]
        twist_idx = {i for i in p.twist_positions if i < total}
        rows_twist = torch.zeros(b, dtype=torch.bool)
        for _ in range(total * per_chord + len(spans) + 2):
            if (state == DONE).all():
                break
            step = last if not guided else ulast + p.guidance * (last - ulast)
            logp = torch.log_softmax(step, dim=-1)
            allowed = self.table[torch.from_numpy(state)]
            if totals is not None:
                allowed = allowed.clone()
                for r in map(int, np.flatnonzero(state == AFTER_BASS)):
                    rest = reach[total - len(chords[r]) - 1]
                    for t, d in zip(self.dur_ids, DURATIONS, strict=True):
                        if d < p.min_duration or not any(tt - used[r] - d in rest for tt in totals):
                            allowed[r, t] = False
            masked = step.masked_fill(~allowed, float("-inf"))
            for r in range(b):  # rows currently inside a twist chord sample hotter
                rows_twist[r] = len(chords[r]) in twist_idx and int(state[r]) < MUST_EOS
            nxt = self._sample(masked, p, gen, rows_twist)
            for r in range(b):
                st = int(state[r])
                if st == DONE:
                    continue
                t = int(nxt[r])
                if st >= MARKER:
                    state[r] = EXPECT_DEG
                    continue
                if t == self.eos:
                    state[r] = DONE
                    continue
                cur[r].append(t)
                if st == AFTER_BASS:  # a duration: counted, but not part of the harmony's
                    used[r] += self.dur_of[t]  # log-probability (surprise is calibrated on it)
                else:
                    lp_cur[r] += float(logp[r, t])
                state[r] = st + 1 if st < AFTER_BASS else EXPECT_DEG
                if len(cur[r]) == per_chord:
                    chords[r].append(cur[r])
                    lps[r].append(float(lp_cur[r]))
                    cur[r], lp_cur[r] = [], 0.0
                    in_span[r] += 1
                    state[r] = EXPECT_DEG
                    if in_span[r] == spans[span_idx[r]]:
                        span_idx[r] += 1
                        in_span[r] = 0
                        if span_idx[r] == len(spans):
                            state[r] = MUST_EOS
                        elif infill:
                            state[r] = MARKER + span_idx[r]
            inp = nxt.view(b, 1).to(dev)
            logits, past = self.model(inp, past)
            last = logits[:, -1].float().cpu()
            if guided:
                ulogits, upast = self.model(inp, upast)
                ulast = ulogits[:, -1].float().cpu()
        out = []
        for r in range(b):
            if len(chords[r]) != total:
                continue
            decoded = [self.tok.decode_chord(self.vocab.strings(ct)) for ct in chords[r]]
            out.append(Candidate(decoded, lps[r], [i in twist_idx for i in range(total)]))
        return out

    @staticmethod
    def _sample(
        logits: torch.Tensor, p: SampleParams, gen: torch.Generator, twist: torch.Tensor
    ) -> torch.Tensor:
        """Nucleus sampling with temperature per row; twist rows: hotter, no nucleus cut."""
        temp = torch.where(twist, p.twist_temperature, p.temperature)[:, None]
        probs = torch.softmax(logits / temp, dim=-1)
        sorted_p, order = probs.sort(dim=-1, descending=True)
        top_p = torch.where(twist, 1.0, p.top_p)[:, None]
        keep = sorted_p.cumsum(dim=-1) - sorted_p < top_p
        keep[:, 0] = True
        sorted_p = sorted_p * keep
        choice = torch.multinomial(sorted_p / sorted_p.sum(-1, keepdim=True), 1, generator=gen)
        return order.gather(-1, choice).squeeze(-1)


def load_vocab(path: Path) -> Vocab:
    return Vocab.from_json(json.loads(path.read_text()))
