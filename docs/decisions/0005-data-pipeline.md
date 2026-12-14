# 0005. Data pipeline: parsing, key detection, segmentation and labels

Date: 2026-12-12 · Status: accepted

## Context

M1 turns six source families (iReal Pro, Hooktheory, Chordonomicon and 17 ChoCo partitions)
into one key-relative, labelled dataset. The spec fixes the steps and leaves many details to
the implementer. This records the choices that shape what the model learns.

## Decision

**Parsing: always from the original notation.** ChoCo's converted Harte labels have errors:
`^9` became a dominant 9, `h7` became `7`, Nottingham `D/f+` became `/b3`, Jazz Corpus `D%7`
became a dominant. Each partition is therefore read in its own dialect. iReal Pro is parsed from
the raw `irealb://` charts by our own chart parser (`ml/data/ireal.py`): cell-based beat
positions, repeats with endings, the `x`/`r` repeat-bar signs, and sections.

`parse_chord.py` maps every dialect onto a set of *named* intervals (so #9 and b3 stay
distinct), and one `classify` function turns those intervals into the canonical chord.
Classification rules:
- b5 on a non-diminished chord is #11; #5 on a seventh chord is b13; a 6 alongside a 7th is a
  13; a 2 or 4 alongside a third is add9/add11.
- A chord with no third and a b7 becomes dom7sus4 when a 4/11 is present; a bare "7(no3)"
  becomes dom7.
- Written-out note lists (`E4,G4`) and pedal markers count as "no chord".

Result: every source is under 0.5% unparseable (the highest is Schubert at 0.46%). This is
tracked in the data report.

**Roman numerals** (Rock Corpus, When in Rome, DCML Mozart) use each corpus's own minor-key
convention (see `parse_roman.py`). Augmented sixths map to the dominant-seventh shape on bVI,
and the Neapolitan to bII6.

**Key detection** keeps the spec's ingredients and learns the weights:
- Features: duration-weighted chord-tone mass relative to the candidate tonic; tonic-triad
  evidence (including a tonic chord with the wrong third); first and last chords; V and IV
  presence; V→I cadences; the competing relative key's tonic.
- Model: a conditional softmax over the 24 keys, fitted on 23k songs with annotated keys.
- Mode weighting: minor songs are 14% of the annotated data and are up-weighted 3x.
  Unweighted, the model learned a strong major prior and kept only 31% of minor songs.
- Results (held-out half): 75.4% exact agreement on all songs and **85.7% on songs kept at
  confidence ≥ 0.6**, which meets the spec's target and is what enters the dataset. 70% of
  songs are kept. Minor recall is 74%.
- Why exact agreement is capped around 75%: relative-key ambiguity in short Hooktheory clips
  and in bossa/pop tunes, plus label noise in iReal forum keys. Three feature sets of
  increasing richness all plateaued there.
- Annotated keys are used wherever a source has them. Detection is used for Chordonomicon,
  RWC-Pop, USpop2002, and the Jazz Corpus, whose annotated keys contradict its chords.
- A rule-based refinement relabels major as mixolydian and minor as dorian when ♭VII or a
  major IV is used and the opposing tone is avoided.

**Normalisation and segmentation.**
- Chords are normalised to the local key. Annotated key changes, N.C., and explicit sections
  (iReal `*A`, Chordonomicon `<verse_1>`) start new sections.
- Immediate repeats are collapsed and their durations summed.
- Sections longer than 16 chords are cut where the harmony repeats back to back (a period of
  2–16 chords). Otherwise they are cut every 8 bars when timing is known, else every 8 chords.
- Every 2–16 chord chunk is a window. Chunks of 8 or more chords also add their two halves, so
  that 4-chord loops, the most common request, are well represented.

**De-duplication.** At most 3 copies of any exact harmony sequence, durations ignored.
Sources are processed cleanest first (Hooktheory, ChoCo, iReal playlists, iReal forum,
Chordonomicon), so the copies kept come from the best sources.

**Labels.**
- *Complexity:* the spec's weights.
  - "Altered tension +1.5" is read as each altered extension (b9, #9, #11, b13) scoring 1.5
    in place of the normal 1.
  - A 6th chord counts like a 7th (one added tone).
  - Five quantile buckets, with tie-aware edges: a third of windows score exactly 0.
- *Harmonic rhythm:* by mean chord length in 4/4 terms. Fast is under 8 sixteenths (under half
  a bar), slow is 24 or more (1.5 bars or longer), medium is in between, unknown when there is
  no timing.
- *Loop:* the last→first root movement is V–I, IV–I or ♭VII–I, or the chords are identical.
- *Style:* ordered keyword rules over each source's genre or style text. Classical, film and
  soundtrack map to `cinematic`; country and bluegrass to `folk`; rap and hip-hop to
  `soulrnb`. In iReal's jazz folder, tempo words such as "Ballad" or "Waltz" stay jazz.
  Hooktheory has no genre and defaults to pop.

**Splits.** By a group key: the normalised title (articles, brackets and punctuation removed),
else source + id, hashed to 90/5/5. The same tune from iReal, the Real Book and Wikifonia
always lands in one split.

**Timing.** Audio-aligned ChoCo partitions are timed in seconds, so their durations are
dropped and they get no DUR tokens. Score sources keep durations in 16ths.

**Weights** (applied at training time, not by duplication): Hooktheory, Billboard,
Isophonics, RWC, JAAH, Weimar, Real Book, Jazz/Rock Corpus and the iReal playlists get 1.5;
USpop and Robbie Williams 1.2; Wikifonia, BiaB, Nottingham, the classical sets and the iReal
forum 1.0; Chordonomicon 0.7.

**Augmentation:** the optional major/minor swap is off.

## Consequences

- Detected keys are about 86% right. The roughly 14% wrong ones are mostly relative-key
  swaps, which still give musical, diatonic sequences, just labelled from vi instead of I.
- Classical harmony feeds the `cinematic` token. If it sounds too baroque, drop
  `when-in-rome`/`mozart` from the cinematic mapping.
- Re-running `make data` is deterministic (seeded splits, sorted inputs, fixed key model).
