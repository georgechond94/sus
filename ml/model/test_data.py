from __future__ import annotations

import itertools

import numpy as np
import pytest

from ml.core.chord import Chord, Quality
from ml.model.data import Batcher, Grammar, Split
from ml.model.tokenizer import Tokenizer, Vocab

Q = Quality
VOCAB = Vocab([["9"], ["b9", "#9", "b13"]])
TOK = Tokenizer(VOCAB)


def _split(progs: list[list[Chord]], with_dur: bool = False) -> Split:
    flat: list[int] = []
    offsets = [0]
    for p in progs:
        for c in p:
            flat += VOCAB.ids(TOK.chord_tokens(c, with_duration=with_dur))
        offsets.append(len(flat))
    n = len(progs)
    controls = np.array(
        [
            [
                VOCAB.id(t)
                for t in (
                    "STYLE_jazz",
                    "CPLX_3",
                    "MODE_major",
                    f"LEN_{len(p)}",
                    "HRHY_medium",
                    "LOOP_no",
                )
            ]
            for p in progs
        ],
        dtype=np.int16,
    )
    return Split(
        np.array(flat, dtype=np.int16),
        np.array(offsets),
        np.array([len(p) for p in progs], dtype=np.int8),
        np.full(n, 5 if with_dur else 4, dtype=np.int8),
        controls,
        np.ones(n, dtype=np.float32),
        np.zeros(n, dtype=np.int16),
        ["test"],
    )


PROG = [
    Chord(d, q, duration=8)
    for d, q in [
        (2, Q.MIN7),
        (7, Q.DOM7),
        (0, Q.MAJ7),
        (9, Q.MIN7),
        (2, Q.MIN7),
        (7, Q.DOM7),
        (0, Q.MAJ7),
        (5, Q.MAJ7),
    ]
]


def test_next_token_targets_cover_chords_and_eos_only() -> None:
    b = Batcher(VOCAB, _split([PROG]), np.random.default_rng(0))
    batch = b.batch(np.array([0]), infill_share=0.0)
    scored = batch.targets[0][batch.targets[0] != -100]
    assert VOCAB.strings(scored[:4].tolist()) == TOK.chord_tokens(PROG[0])
    assert VOCAB.token(int(scored[-1])) == "EOS"
    assert len(scored) == 4 * len(PROG) + 1


@pytest.mark.parametrize("seed", range(40))
def test_infilling_reassembles_the_original(seed: int) -> None:
    b = Batcher(VOCAB, _split([PROG], with_dur=True), np.random.default_rng(seed))
    toks, start = b.example(0, infill=True, dropout=0.0)
    s = VOCAB.strings(toks)
    assert s[start] == "SEP"
    body, tail = s[8:start], s[start + 1 : -1]
    assert s[-1] == "EOS"
    # Fill each MASK_k in the body with the tokens after MASK_k in the tail.
    spans: dict[str, list[str]] = {}
    cur = None
    for t in tail:
        if t.startswith("MASK_"):
            cur = t
            spans[cur] = []
        else:
            assert cur is not None
            spans[cur].append(t)
    k = len(spans)
    assert 1 <= k <= 3
    filled = [x for t in body for x in (spans[t] if t.startswith("MASK_") else [t])]
    assert filled == [t for c in PROG for t in TOK.chord_tokens(c, with_duration=True)]
    masked_chords = sum(len(v) for v in spans.values()) // 5
    assert 0.2 * len(PROG) - 1 <= masked_chords <= 0.6 * len(PROG) + 1
    mask_positions = [i for i, t in enumerate(body) if t.startswith("MASK_")]
    assert all(b2 - a2 > 1 for a2, b2 in itertools.pairwise(mask_positions))


def test_control_dropout_rate() -> None:
    b = Batcher(VOCAB, _split([PROG]), np.random.default_rng(1))
    anys = sum(
        VOCAB.token(t).endswith("_any") for _ in range(2000) for t in b.controls(0, 0.15)[1:7]
    )
    assert 0.13 < anys / (2000 * 6) < 0.17


def test_grammar_only_allows_well_formed_chords() -> None:
    g = Grammar(VOCAB)
    start = g.allowed("start", with_dur=False, can_end=True)
    assert start[VOCAB.id("DEG_0")]
    assert start[VOCAB.id("EOS")]
    assert not start[VOCAB.id("QUAL_maj")]
    assert not g.allowed("start", with_dur=False, can_end=False)[VOCAB.id("EOS")]
    q = g.allowed("DEG", False, True)
    assert q[VOCAB.id("QUAL_dom7")]
    assert not q[VOCAB.id("QUAL_power")]
    assert not q[VOCAB.id("DEG_1")]
    e = g.allowed("QUAL", False, True)
    assert e[VOCAB.id("EXT_none")]
    assert e[VOCAB.id("EXT_9")]
    assert not e[VOCAB.id("EXT_rare")]
    assert g.allowed("BASS", True, True)[VOCAB.id("DUR_8")]
    assert not g.allowed("BASS", False, True)[VOCAB.id("DUR_8")]
