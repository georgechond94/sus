# 0002. Canonical chord, token layout and display conventions

Date: 2026-12-12 · Status: accepted

## Context

Python (`ml/core/chord.py`, `ml/model/tokenizer.py`, `ml/core/format.py`) and C++
(`engine-cpp/core/`) must agree byte for byte. The spec fixes the fields and token families but
leaves normalisation, ordering and some vocabulary details open. The `EXT_*` vocabulary only
keeps combos that occur at least 50 times, so equivalent spellings must collapse to one form or
they will fragment it.

## Decision

**Quality enum** = the spec's 15 qualities plus **`dom7sus4`** (C7sus4, C9sus4 = dom7sus4 + {9}).
7sus4 is everywhere in jazz charts and has no faithful mapping onto the spec's list (sus4 has no
seventh; dom7 + 11 implies a 3rd). Added at the end of the enum so it does not shift other ids.

**Canonical form**, applied on construction (a non-canonical `Chord` cannot exist):

1. `bass == degree` becomes `bass = null` (root position).
2. Power chords take no extensions.
3. On seventh qualities (dom7, maj7, min7, m7b5, dim7, minmaj7, dom7sus4): `add9 → 9`,
   `add11 → 11`; a natural 9 is dropped when a natural 11 or 13 is present (implied), so
   C7(9,13) == C13 and Am7(9,11) == Am11. The voicing engine treats the implied 9 as optional.
4. On all other qualities: `9 → add9`, `11 → add11` (so C(9) == Cadd9, C6(9) == C6/9).
5. Extensions are kept in the canonical order `b9 9 #9 11 #11 b13 13 add9 add11`.
6. ♯5 and ♭5 on dominants are spelled by the parser as b13 and #11 (C7♯5 = C7(♭13)).
7. Duration is optional (`null` when the source has no timing); it is not part of harmony
   equality (`harmony_equals`).

**Tokens.** Fixed tokens come first, in this order, and never move:
`PAD BOS EOS SEP BAR NC MASK_0..15 | DEG_0..11 | QUAL_* (enum order) | EXT_none EXT_rare |
BASS_root BASS_0..11 | DUR_1..32 | STYLE_any STYLE_* | CPLX_any CPLX_1..5 | MODE_any MODE_* |
LEN_any LEN_1..16 | HRHY_any HRHY_* | LOOP_any LOOP_no LOOP_yes` (124 tokens). The data-dependent
`EXT_<combo>` tokens (`EXT_b9+#9+b13`) follow, sorted by size and then canonical order, so a
data change never moves a fixed id.

- **Every control is always present** in a fixed-length 8-token prefix; a dropped or "auto"
  control is `*_any`. The spec's `<LOOP>` flag becomes `LOOP_yes / LOOP_no / LOOP_any`, so
  "not looping" and "don't care" differ, as classifier-free guidance needs.
- An extension combo not in the vocab encodes as `EXT_rare`, which decodes to no extensions.
  The data pipeline may prefer reducing rare combos to a frequent subset (decided in M1).
- `NC` (no chord) is in the vocabulary, but a decoded progression never contains it.
- `DUR` uses the nearest bucket in log space, using the exact integer test `d² < lo·hi`, so the
  two languages cannot round differently. Durations of 32 or more map to `DUR_32`.
- Vocab hash = SHA-256 of the newline-joined token list. Loaders rebuild the vocab from its
  combos and refuse the file unless both the tokens and the hash match.

**Display** (symbols and Roman numerals; never seen by the model):

- Roman numerals are relative to the tonic's **major** scale (Berklee style): ♭III, ♭VI and
  ♭VII in minor.
- Chromatic roots are spelled flat (♭II, ♭VI), except diminished-family chords, which are spelled
  as raised degrees (♯i°7, ♯ivø7), matching passing-diminished usage.
- Dominant sevenths are labelled `V7/x` when they are not diatonic to the mode, the target is
  diatonic, is not the tonic, and is not a diminished triad. So E7 in C is V7/vi, Bb7 in C is
  ♭VII7, and G7 in G mixolydian is I7.
- Key signatures follow the conventional choices (D♭, E♭, G♭, A♭, B♭ majors; C♯, F♯ and G♯ minor;
  modes use their parent major). A root spelled C♭/F♭/E♯/B♯ that is not in the key, or any
  double accidental, is respelled using the key's flat or sharp preference: in E♭ major the
  ♭II is E, not F♭. The bass is spelled as an interval above the displayed root, so G♯7/B♯
  keeps its B♯.
- The Roman numeral omits the slash bass, which the chord symbol already shows (the UI shows
  both, as in the spec: D7/F♯ and V7/V).

## Consequences

- Vocabulary stays near 140 tokens for a realistic corpus (inside the spec's 150–300 once more
  combos appear).
- Some information is deliberately lost: C7(9,13) cannot be told apart from C13. This is
  reversible, because the parser keeps raw symbols in the raw records.
- Display conventions are a matter of taste. They are pinned in
  `tests/golden/chords.json`, so a change updates that file in one place for both languages.
