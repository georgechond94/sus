"""M0 demo: show progressions as symbols, Roman numerals and model tokens.

uv run python -m ml.core.demo [--tonic 7] [--mode minor]
"""

from __future__ import annotations

import argparse

from ml.core.chord import Chord, Extension, Quality
from ml.core.controls import Controls, HarmonicRhythm, Style
from ml.core.format import chord_symbol, roman_numeral
from ml.core.golden import VOCAB_COMBOS
from ml.core.key import Key, Mode
from ml.model.tokenizer import Tokenizer, Vocab

Q = Quality
E = Extension
EXAMPLES: dict[str, list[Chord]] = {
    "ii-V-I with a secondary dominant": [
        Chord(0, Q.MAJ7, (E.N9,), duration=16),
        Chord(9, Q.DOM7, (E.B9,), duration=16),
        Chord(2, Q.MIN7, (E.N9,), duration=8),
        Chord(7, Q.DOM7, (E.B9, E.S9, E.B13), duration=8),
        Chord(0, Q.MAJ6, (E.N9,), duration=32),
    ],
    "passing diminished, slash bass, tritone sub": [
        Chord(0, Q.MAJ7, duration=8),
        Chord(1, Q.DIM7, duration=8),
        Chord(2, Q.MIN7, duration=8),
        Chord(2, Q.DOM7, bass=6, duration=8),
        Chord(1, Q.DOM7, (E.S11,), duration=16),
        Chord(0, Q.MAJ, bass=4, duration=16),
    ],
}


def main(argv: list[str] | None = None) -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tonic", type=int, default=0, help="pitch class of the tonic, C=0")
    ap.add_argument("--mode", default="major", choices=[m.value for m in Mode])
    args = ap.parse_args(argv)
    key = Key(args.tonic, Mode(args.mode))
    vocab = Vocab(c.split("+") for c in VOCAB_COMBOS)
    tok = Tokenizer(vocab)
    print(f"vocab: {len(vocab)} tokens, hash {vocab.hash[:16]}…   key: {key.tonic} {key.mode}\n")
    for title, chords in EXAMPLES.items():
        print(f"## {title}")
        for c in chords:
            tokens = " ".join(tok.chord_tokens(c, with_duration=True))
            print(f"  {chord_symbol(c, key):14} {roman_numeral(c, key):16} {tokens}")
        controls = Controls(Style.JAZZ, 4, key.mode, len(chords), HarmonicRhythm.MEDIUM, loop=True)
        ids = tok.encode(controls, chords, with_durations=True)
        assert list(tok.decode(ids).chords) == chords, "round trip failed"
        print(f"  -> {len(ids)} ids, decodes back exactly: {ids[:12]}…\n")


if __name__ == "__main__":
    main()
