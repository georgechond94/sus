"""Chord tokenizer (see docs/DESIGN.md, "Model tokens").

Each chord is DEG QUAL EXT BASS [DUR]. A sequence is
    BOS STYLE CPLX MODE LEN HRHY LOOP SEP <chords...> EOS
with every control always present (``*_any`` when unconditioned), so the prefix has a fixed
length. Fixed tokens come first and never move; the data-dependent EXT_<combo> tokens come
last. The C++ twin is engine-cpp/core/tokenizer.hpp; both are pinned by tests/golden/.
"""

from __future__ import annotations

import hashlib
import itertools
from collections.abc import Iterable, Mapping, Sequence
from dataclasses import dataclass
from typing import Any

from ml.core.chord import EXTENSIONS, QUALITIES, Chord, Extension, sort_extensions
from ml.core.controls import MAX_CHORDS, MAX_COMPLEXITY, Controls, HarmonicRhythm, Style
from ml.core.key import Mode

VOCAB_FORMAT = "chordgen-vocab"
VOCAB_VERSION = 1
NUM_MASKS = 16
DURATIONS: tuple[int, ...] = (1, 2, 3, 4, 6, 8, 12, 16, 24, 32)

PAD, BOS, EOS, SEP, BAR, NC = "PAD", "BOS", "EOS", "SEP", "BAR", "NC"
EXT_NONE, EXT_RARE = "EXT_none", "EXT_rare"
BASS_ROOT = "BASS_root"
ANY = "any"


class TokenizeError(ValueError):
    pass


def ext_combo_name(exts: Sequence[Extension]) -> str:
    """'b9+#9+b13' for a canonical extension tuple; 'none' when empty."""
    return "+".join(e.value for e in exts) if exts else "none"


def parse_ext_combo(name: str) -> tuple[Extension, ...]:
    if name == "none":
        return ()
    parts = name.split("+")
    try:
        exts = [Extension(p) for p in parts]
    except ValueError as e:
        raise TokenizeError(f"bad extension combo {name!r}") from e
    if len(set(exts)) != len(exts) or tuple(exts) != sort_extensions(exts):
        raise TokenizeError(f"extension combo {name!r} is not canonical")
    return tuple(exts)


def fixed_tokens() -> list[str]:
    """Every token that does not depend on the training data, in id order."""
    t = [PAD, BOS, EOS, SEP, BAR, NC]
    t += [f"MASK_{k}" for k in range(NUM_MASKS)]
    t += [f"DEG_{d}" for d in range(12)]
    t += [f"QUAL_{q.value}" for q in QUALITIES]
    t += [EXT_NONE, EXT_RARE]
    t += [BASS_ROOT] + [f"BASS_{b}" for b in range(12)]
    t += [f"DUR_{d}" for d in DURATIONS]
    t += [f"STYLE_{ANY}"] + [f"STYLE_{s.value}" for s in Style]
    t += [f"CPLX_{ANY}"] + [f"CPLX_{c}" for c in range(1, MAX_COMPLEXITY + 1)]
    t += [f"MODE_{ANY}"] + [f"MODE_{m.value}" for m in Mode]
    t += [f"LEN_{ANY}"] + [f"LEN_{n}" for n in range(1, MAX_CHORDS + 1)]
    t += [f"HRHY_{ANY}"] + [f"HRHY_{h.value}" for h in HarmonicRhythm]
    t += [f"LOOP_{ANY}", "LOOP_no", "LOOP_yes"]
    return t


def quantize_duration(sixteenths: int) -> int:
    """Nearest DUR bucket in log space; values above 32 clamp to 32.

    Uses exact integer comparison (d*d vs a*b is the log-midpoint test), so Python and C++
    cannot disagree on rounding.
    """
    if sixteenths < 1:
        raise TokenizeError(f"duration must be >= 1, got {sixteenths}")
    if sixteenths >= DURATIONS[-1]:
        return DURATIONS[-1]
    for lo, hi in itertools.pairwise(DURATIONS):
        if sixteenths <= hi:
            return lo if sixteenths * sixteenths < lo * hi else hi
    raise AssertionError("unreachable")


class Vocab:
    """Token <-> id mapping. Built from the extension combos frequent in the training data."""

    def __init__(self, extension_combos: Iterable[Iterable[Extension | str]] = ()) -> None:
        combos: set[tuple[Extension, ...]] = set()
        for combo in extension_combos:
            raw = [Extension(e) for e in combo]
            exts = sort_extensions(raw)
            if not exts:
                raise TokenizeError("the empty combo is EXT_none, not a data combo")
            if len(set(exts)) != len(exts):
                raise TokenizeError(f"duplicate extension in combo {raw}")
            combos.add(exts)
        index = {e: i for i, e in enumerate(EXTENSIONS)}
        self.extension_combos: tuple[tuple[Extension, ...], ...] = tuple(
            sorted(combos, key=lambda c: (len(c), [index[e] for e in c]))
        )
        self.tokens: tuple[str, ...] = tuple(
            fixed_tokens() + [f"EXT_{ext_combo_name(c)}" for c in self.extension_combos]
        )
        self._ids: dict[str, int] = {t: i for i, t in enumerate(self.tokens)}

    def __len__(self) -> int:
        return len(self.tokens)

    def id(self, token: str) -> int:
        try:
            return self._ids[token]
        except KeyError as e:
            raise TokenizeError(f"unknown token {token!r}") from e

    def token(self, token_id: int) -> str:
        if not 0 <= token_id < len(self.tokens):
            raise TokenizeError(f"token id {token_id} out of range")
        return self.tokens[token_id]

    def ids(self, tokens: Iterable[str]) -> list[int]:
        return [self.id(t) for t in tokens]

    def strings(self, ids: Iterable[int]) -> list[str]:
        return [self.token(i) for i in ids]

    @property
    def hash(self) -> str:
        """sha256 of the newline-joined token list. Models record it; loaders check it."""
        return hashlib.sha256("\n".join(self.tokens).encode("utf-8")).hexdigest()

    def to_json(self) -> dict[str, Any]:
        return {
            "format": VOCAB_FORMAT,
            "version": VOCAB_VERSION,
            "extension_combos": [ext_combo_name(c) for c in self.extension_combos],
            "tokens": list(self.tokens),
            "hash": self.hash,
        }

    @staticmethod
    def from_json(obj: Mapping[str, Any]) -> Vocab:
        if obj.get("format") != VOCAB_FORMAT or obj.get("version") != VOCAB_VERSION:
            raise TokenizeError("not a chordgen vocab v1 file")
        v = Vocab(parse_ext_combo(n) for n in obj["extension_combos"])
        if list(v.tokens) != list(obj["tokens"]) or v.hash != obj["hash"]:
            raise TokenizeError("vocab file does not match this tokenizer (hash mismatch)")
        return v


@dataclass(frozen=True, slots=True)
class Decoded:
    controls: Controls
    chords: tuple[Chord, ...]


class Tokenizer:
    def __init__(self, vocab: Vocab) -> None:
        self.vocab = vocab
        self._combos = frozenset(vocab.extension_combos)

    # Encoding -------------------------------------------------------------------------

    def chord_tokens(self, chord: Chord, with_duration: bool = False) -> list[str]:
        exts = chord.extensions
        if not exts:
            ext = EXT_NONE
        elif exts in self._combos:
            ext = f"EXT_{ext_combo_name(exts)}"
        else:
            ext = EXT_RARE
        out = [
            f"DEG_{chord.degree}",
            f"QUAL_{chord.quality.value}",
            ext,
            BASS_ROOT if chord.bass is None else f"BASS_{chord.bass}",
        ]
        if with_duration:
            if chord.duration is None:
                raise TokenizeError("with_duration=True but the chord has no duration")
            out.append(f"DUR_{quantize_duration(chord.duration)}")
        return out

    @staticmethod
    def control_tokens(c: Controls) -> list[str]:
        def opt(prefix: str, value: object) -> str:
            return f"{prefix}_{ANY if value is None else value}"

        loop = ANY if c.loop is None else ("yes" if c.loop else "no")
        return [
            BOS,
            opt("STYLE", c.style.value if c.style else None),
            opt("CPLX", c.complexity),
            opt("MODE", c.mode.value if c.mode else None),
            opt("LEN", c.length),
            opt("HRHY", c.harmonic_rhythm.value if c.harmonic_rhythm else None),
            f"LOOP_{loop}",
            SEP,
        ]

    def sequence_tokens(
        self, controls: Controls, chords: Sequence[Chord], with_durations: bool = False
    ) -> list[str]:
        out = self.control_tokens(controls)
        for ch in chords:
            out += self.chord_tokens(ch, with_durations)
        out.append(EOS)
        return out

    def encode(
        self, controls: Controls, chords: Sequence[Chord], with_durations: bool = False
    ) -> list[int]:
        return self.vocab.ids(self.sequence_tokens(controls, chords, with_durations))

    # Decoding -------------------------------------------------------------------------

    @staticmethod
    def _value(token: str, prefix: str) -> str:
        if not token.startswith(prefix + "_"):
            raise TokenizeError(f"expected {prefix}_*, got {token!r}")
        return token[len(prefix) + 1 :]

    def decode_chord(self, tokens: Sequence[str]) -> Chord:
        """Decode DEG QUAL EXT BASS [DUR]. EXT_rare decodes to no extensions."""
        if len(tokens) not in (4, 5):
            raise TokenizeError(f"a chord is 4 or 5 tokens, got {list(tokens)}")
        deg = int(self._value(tokens[0], "DEG"))
        qual = self._value(tokens[1], "QUAL")
        ext = self._value(tokens[2], "EXT")
        exts = () if ext == "rare" else parse_ext_combo(ext)
        bass_s = self._value(tokens[3], "BASS")
        bass = None if bass_s == "root" else int(bass_s)
        dur = int(self._value(tokens[4], "DUR")) if len(tokens) == 5 else None
        return Chord(deg, qual, exts, bass, dur)  # type: ignore[arg-type]

    def decode_tokens(self, tokens: Sequence[str]) -> Decoded:
        """Strictly decode a full sequence. Raises TokenizeError on any grammar violation."""
        for t in tokens:
            self.vocab.id(t)  # unknown tokens are an error
        if len(tokens) < 9 or tokens[0] != BOS or tokens[7] != SEP:
            raise TokenizeError("sequence must start with BOS, six controls and SEP")
        vals = [
            self._value(t, p)
            for t, p in zip(
                tokens[1:7], ("STYLE", "CPLX", "MODE", "LEN", "HRHY", "LOOP"), strict=True
            )
        ]

        def opt(v: str) -> str | None:
            return None if v == ANY else v

        style, cplx, mode, length, hrhy, loop = (opt(v) for v in vals)
        controls = Controls(
            style=Style(style) if style else None,
            complexity=int(cplx) if cplx else None,
            mode=Mode(mode) if mode else None,
            length=int(length) if length else None,
            harmonic_rhythm=HarmonicRhythm(hrhy) if hrhy else None,
            loop=None if loop is None else loop == "yes",
        )
        chords: list[Chord] = []
        i = 8
        while True:
            if i >= len(tokens):
                raise TokenizeError("missing EOS")
            t = tokens[i]
            if t == EOS:
                break
            if t == BAR:
                i += 1
                continue
            n = 5 if i + 4 < len(tokens) and tokens[i + 4].startswith("DUR_") else 4
            chords.append(self.decode_chord(tokens[i : i + n]))
            i += n
        if any(t != PAD for t in tokens[i + 1 :]):
            raise TokenizeError("only PAD may follow EOS")
        return Decoded(controls, tuple(chords))

    def decode(self, ids: Sequence[int]) -> Decoded:
        return self.decode_tokens(self.vocab.strings(ids))
