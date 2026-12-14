# sus: design

This is the design sus was built from. It was written before the code; where the code took a
different path, the decision records in [decisions/](decisions/) explain why, and they win.
The milestone names (M0–M9) used throughout the docs and code comments are listed under
[Build history](#build-history).

## Product vision

> **Update 2026-12-12 (ADR 0004):** v1 ships as a **Max for Live device** (C++ Max external + `.amxd`) for Live 12 Suite. The JUCE plugin described below becomes an extension after M9; where this spec says "plugin", read "device" for v1.

We are building a MIDI plugin that generates chord progressions people want to keep, and that can be played live as an instrument. It outputs MIDI only, with no audio. A trained harmony model decides which chords to use, and hand-built engines decide how they are voiced and played.

**What makes it different**

- **Interesting but sensible progressions.** A conditional transformer, trained on large chord corpora, supplies idiomatic harmony. Separate controls for complexity and surprise push it away from clichés without making it random.
- **From simple to jazz.** Complexity runs from diatonic triads to altered dominants, tritone subs, passing diminished chords and slash chords.
- **Groove, not block chords.** Swing, syncopation (anticipations), strumming, comping patterns and per-loop variation. Four straight whole-note chords must still be one click away.
- **Playable.** Keys trigger chord slots, any key can build a chord on that root, and the mod wheel and velocity shape tension and voicing live.
- **Lock and re-roll.** Lock any chords, regenerate the rest, and the result still connects musically. This comes from training the model on infilling.

**Non-goals for v1**

- Generating audio or bundling a synth
- Melody or bassline generation beyond the bass voice of each chord
- Analysing audio (no audio-to-MIDI)
- Mobile or web plugin formats
- A cloud service: everything runs locally and offline

**Success criteria**

- In blind listening, the listener prefers transformer output to the Markov baseline in at least 70% of pairs at matched settings.
- At least 1 in 3 generated progressions at default settings is "worth keeping" (rated 4 or 5 on a 5-point scale).
- Complexity is monotonic: the average chord-complexity score rises at every step of the slider (checked automatically).
- Re-rolling 4 unlocked chords takes under 150 ms on a 2020-era laptop CPU.
- Zero MIDI timing drift against the host over a 10-minute loop at 174 BPM.
- Works as a Max for Live device in Ableton Live 12 Suite on macOS (v1, ADR 0004). JUCE extension: loads in at least one other DAW (Reaper or Logic).

## System architecture

Training and data work happen offline in Python. The plugin ships only the exported model files, plus a C++ engine that is shared with the test harness through Python bindings.

```
OFFLINE (Python, ml/):  Chord corpora -> Data pipeline -> Training (PyTorch) -> Model files (.onnx, vocab, Markov)
                                                                                     | bundled into the plugin
PLUGIN (C++), background thread:  Controls + UI -> Generator (sample 64, rerank) -> Progression (+ alternatives)
                                                                                     | atomic swap
PLUGIN (C++), audio thread:       MIDI in (play modes, zones) -> Voicing -> Rhythm -> MIDI out (to synth track)
```

The generator runs on a background thread and hands finished progressions to the audio thread with an atomic swap. Voicing and rhythm run in real time, so every knob responds while playing.

**Repo layout**

```
sus/
  docs/DESIGN.md            # this document
  docs/decisions/           # ADRs
  schemas/                  # JSON schemas: chord, progression, pattern, model card
  config/                   # rerank.json, styles.json, low-interval limits
  presets/patterns/         # rhythm patterns (JSON)
  ml/
    data/                   # source adapters, parser, key detection, labels, report
    baseline/               # Markov model + exporter
    model/                  # tokenizer, transformer, training, sampling, export
    eval/                   # metrics, listening packs
  engine-cpp/               # header-mostly C++20 library, no JUCE dependency
    core/                   # Chord, Progression, tokenizer
    generator/              # transformer forward pass, sampler, reranker, taste, Markov fallback
    voicing/
    rhythm/
    device/                 # the real-time device core: player, params, state, paths
    max/                    # the Max external sus~
    python/                 # pybind11 bindings for the harness and tests
    tests/                  # Catch2 unit, property and golden tests
  ml/device/                # builds the .amxd; its jsui/js scripts; package checks
  harness/
    server/                 # FastAPI
    web/                    # Vite + TypeScript, WebMIDI
  Makefile                  # data, train, export, device, package, bench
```

The engine library has no JUCE dependency, so it can be unit-tested headless and reused in the harness.

## Chord representation and tokens

Chords are stored and modelled relative to the key, never as absolute pitches. One canonical chord format is shared by the Python and C++ code and pinned by golden-file tests, so the two can never disagree.

**Canonical chord (`Chord`)**

| Field | Type | Values | Example (in C major: D7/F#) |
| --- | --- | --- | --- |
| `degree` | int 0–11 | Chord root, in semitones above the key's tonic | 2 |
| `quality` | enum | maj, min, dim, aug, sus2, sus4, dom7, maj7, min7, m7b5, dim7, minmaj7, maj6, min6, power, dom7sus4 (added, ADR 0002) | dom7 |
| `extensions` | set | 9, b9, #9, 11, #11, 13, b13, add9, add11 | {} |
| `bass` | int 0–11 or null | Bass degree when it is not the root (slash chord or inversion) | 6 |
| `duration` | int or null | Length in 16th notes; null when the source has no timing | 8 |

A progression is a `key` (tonic 0–11 + mode), a `meter` (default 4/4) and a list of `Chord`s. A Roman-numeral formatter (`V7/V`, `♭VImaj7`, `iiø7`) is for display only. The model never sees Roman-numeral strings, because spelling choices (♯IV vs ♭V) would split the vocabulary.

**Model tokens**

Each chord becomes four tokens, in fixed order:

```
<DEG_2> <QUAL_dom7> <EXT_none> <BASS_6>   then   <DUR_8>
```

- `DEG_0`…`DEG_11` (12), `QUAL_*` (\~15), `EXT_*` (one token per extension combination that appears at least 50 times in the training data, plus `EXT_none` and `EXT_rare`), `BASS_root` + `BASS_0`…`BASS_11`.
- `DUR_*` tokens (1, 2, 3, 4, 6, 8, 12, 16, 24, 32 sixteenths) are optional. They are only emitted when the training source has reliable timing (Hooktheory, iReal). Otherwise they are dropped, and the rhythm engine decides durations.
- `BAR` marks a barline where known.
- Special tokens: `BOS`, `EOS`, `PAD`, `MASK_k` (infilling sentinels, k = 0–15), `SEP`.
- Control prefix tokens (see Transformer model): `<CPLX_1..5>`, `<STYLE_*>`, `<MODE_major|minor|dorian|mixolydian|other>`, `<LEN_1..16>`, `<HRHY_*>` (harmonic rhythm bucket), `<LOOP>` (the progression must loop back to its first chord).
- *Implemented as (ADR 0002):* every control is always present in a fixed 8-token prefix `BOS STYLE CPLX MODE LEN HRHY LOOP SEP`, each with an `*_any` value for "dropped / auto"; LOOP is `LOOP_yes|LOOP_no|LOOP_any`. Canonical chord normalisation, the fixed token order and display conventions are in `docs/decisions/0002-canonical-chord.md`.

Expect a vocabulary of about 150–300 tokens. Write the tokenizer in Python and C++ (`engine-cpp/tokenizer`), and test both against the same golden JSON fixtures.

**Chord symbol parsing**

The datasets spell chords in many ways (`C:maj7`, `Cmaj7`, `CΔ7`, `CM7`, `C^7`, `C-7`, `Cm7`, `Cø`, `C7alt`, `C/E`, Harte syntax `C:(3,5,b7)`). Build one parser (`ml/data/parse_chord.py`) with:

- A table of aliases and at least 300 unit tests of real symbols taken from each corpus
- A strict mode that reports unknown symbols, and a counter of failures per dataset. Target under 0.5% unparseable per dataset. Log the top 50 failures and fix the parser for them.
- `7alt` maps to dom7 + {b9, #9, b13}. Power chords and `N` (no chord) are kept as tokens, but filtered out of generation.

## Data pipeline

The pipeline turns several public chord corpora into one clean, key-relative, labelled dataset in Parquet. It is a reproducible `make data` command. Raw downloads never enter git.

**Candidate sources.** Verify each one's current location, size and licence before you download it, and record the result in `ml/data/SOURCES.md`.

| Source | What it adds | Notes |
| --- | --- | --- |
| Chordonomicon | Very large pop/rock/folk corpus with genre tags | Scraped user charts: noisy keys, many duplicates |
| iReal Pro jazz standards corpora (e.g. "jazz1350") | Jazz harmony with bar timing | Main source for complexity 4–5 |
| Hooktheory / TheoryTab | Roman-numeral, key-annotated, with timing | Check the API terms; may need an account |
| McGill Billboard | Expert-annotated pop with timing | Small but clean |
| ChoCo (Chord Corpus) | Many datasets already harmonised to one format | May replace several parsers |
| Weimar Jazz Database | Solos with chord changes | Use the chord changes only |

Sources that need an account, an API key or a licence agreement are skipped. No site is scraped against its terms.

**Steps**

1. **Ingest:** one adapter per source in `ml/data/sources/<name>.py`, writing raw records `{source, song_id, title?, artist?, genre?, year?, key?, chords: [symbol, duration?]}`.
2. **Parse** each symbol into a `Chord` (see Chord representation). Drop songs with more than 5% unparseable chords.
3. **Key detection** where the key is missing or unreliable: score all 24 major/minor keys by how many chord tones fit the scale, weighted by duration, with a bonus when the first or last chord is the tonic. Store a confidence value. Keep songs with confidence ≥ 0.6, and test against songs whose key is annotated (target ≥ 85% agreement).
4. **Normalise** to the key: every root and bass becomes a degree relative to the tonic. Store the mode separately.
5. **Segment:** cut songs into sections at repeated patterns or at 4/8/16-bar boundaries. Training examples are windows of 2–16 chords. Collapse immediate repeats of the same chord, keeping their summed duration.
6. **De-duplicate:** hash the normalised chord sequence of each section. Keep at most 3 copies of any exact sequence corpus-wide, so I–V–vi–IV does not drown everything.
7. **Auto-label** every window with the control labels below.
8. **Split** by song, never by window: 90/5/5 train/validation/test. Every iReal and Billboard song goes in one split only.

**Auto-labels (stored as columns, turned into control tokens)**

| Label | How it is computed | Buckets |
| --- | --- | --- |
| Complexity | Weighted sum per chord: 7th +1, each extension +1, altered tension +1.5, non-diatonic root +1.5, slash/inversion +0.5, dim/aug +1; averaged over the window | 5 quantiles, computed on the whole corpus (CPLX\_1–5) |
| Style | Genre tag from the source; iReal → jazz; map to about 10 styles (pop, rock, folk, jazz, blues, soul/rnb, gospel, latin, electronic, cinematic, other) | One token |
| Mode | From key detection | major, minor, dorian, mixolydian, other |
| Length | Chord count | LEN\_1–16 |
| Harmonic rhythm | Mean chord duration where timing exists | fast / medium / slow / unknown |
| Loops | The last chord resolves to the first (a V–I, IV–I or ♭VII–I movement, or the same chord) | LOOP flag |

Also store per-chord surprisal under the baseline Markov model. It is used later for evaluation and for the surprise control.

**Augmentation:** none is needed for transposition, because the data is key-relative. Optionally swap major/minor modes on 5% of pop examples via relative-key mapping, flagged so it can be switched off.

**Checks (`make data-report`):** an HTML report of chord counts by source, the top 100 n-grams, the complexity histogram, the style balance, parse failure rates and key-detection confidence. It was reviewed once at the end of M1.

## Baseline Markov model

Build a variable-order Markov model first. It is the yardstick the transformer must beat, and it also runs as a fallback inside the plugin if model loading fails.

- Whole-chord states (degree + quality + extensions + bass). Orders 1–3, with Kneser–Ney or Witten–Bell backoff.
- Conditioned on style and complexity bucket: a separate table per (style, CPLX), backing off to the global table when a cell has fewer than 2,000 transitions.
- Generation: sample forward with temperature. For `LOOP`, use rejection sampling (up to 500 tries) until the last chord leads into the first, scored by the order-1 transition probability last → first.
- Lock-and-re-roll: resample the unlocked positions by Gibbs sampling over the bigram scores of their neighbours, for 50 sweeps.
- Export as a compact JSON or binary table that the C++ engine can load (`engine-cpp/markov`). There is no size cap (ADR 0008): the fallback also carries per (style, complexity, mode) tables and order-2 rows so it honours the controls.

Deliverables: `ml/baseline/markov.py`, a perplexity number on the test split, and a listening pack of 40 progressions (8 per complexity level).

## Transformer model

The harmony model is a small decoder-only transformer. Control tokens are prepended to every sequence, and it is trained with a mix of next-token and infilling objectives. Everything is in PyTorch under `ml/model/`.

**Architecture (starting point; tune within these ranges)**

| Setting | Start | Range |
| --- | --- | --- |
| Layers | 6 | 4–8 |
| Model width (d\_model) | 384 | 256–512 |
| Attention heads | 6 | 4–8 |
| Feed-forward width | 4 × d\_model | — |
| Context | 128 tokens | 96–256 |
| Position encoding | RoPE | — |
| Parameters | about 10M | 5–20M |
| Dropout | 0.1 | 0.05–0.2 |

Keep the vocabulary small and the model small. It must run on a CPU in under 150 ms for a full 8-chord generation with 64 candidates (see Sampling).

**Sequence format**

```
BOS <STYLE_jazz> <CPLX_4> <MODE_major> <LEN_8> <HRHY_medium> <LOOP> SEP  [chord tokens …]  EOS
```

During training, drop each control token at random (replace it with `<STYLE_any>`, `<CPLX_any>` and so on) with probability 0.15. This lets the model run unconditioned, which classifier-free guidance needs, and lets users leave a control on "auto".

**Training objectives (mixed per batch)**

1. **Next-token (60%).** Standard causal language modelling on the full sequence.
2. **Infilling (40%).** Fill-in-the-middle in the style of T5 span corruption, rearranged for a decoder: choose 1–3 spans covering 20–60% of the chords, replace each with `MASK_k` in the prefix, then append `SEP MASK_0 [span 0 tokens] MASK_1 [span 1 tokens] … EOS`. Only the appended part is scored. This powers lock-and-re-roll and "reharmonise this bar".

Use grammar-constrained decoding at both training-time evaluation and inference: after a `DEG` token only `QUAL` tokens are legal, and so on. This makes malformed chords impossible.

**Training setup**

- AdamW, learning rate 3e-4 with cosine decay, 2k warmup steps, batch size of about 64k tokens, bf16. Early stopping on validation loss of the infilling objective.
- First do a local run on a 1% sample to check the pipeline end to end on CPU or Apple MPS. Then do a full run on one GPU. A cloud GPU is only worth renting if a local run takes more than about 12 hours.
- Track with a local tool (TensorBoard or Aim). Do not send data to third-party services without asking.
- Save checkpoints with a `model_card.json`: data version hash, vocab hash, git commit, metrics.

**Fine-tuning for jazz (optional, after the first full model)**

If the jazz output is weak, fine-tune for a short run on iReal and the jazz-tagged portion only, with `<STYLE_jazz>`. Compare it against the base model in the listening pack.

**Export**

- Export to ONNX with a KV cache (separate prefill and decode graphs). Verify the logits match PyTorch to within 1e-4 on 100 fixed inputs.
- Quantise to int8 if it is over 150 ms. Check that the quality metrics move by less than 2%.
- Ship the tokenizer vocabulary as JSON beside the `.onnx` file. The plugin refuses a model whose vocab hash does not match.

## Sampling, controls and reranking

The user's controls steer generation in three places: the control tokens, the sampler and the reranker. Each generation samples 64 candidates in one batch, filters out invalid ones, scores the rest and returns the best. The next 3 best are kept as "alternatives" the user can flip through.

**How each user control is implemented**

| Control | Range | Mechanism |
| --- | --- | --- |
| Chords | 1–16 | `<LEN_n>` token + hard stop after n chords |
| Complexity | 1–5, continuous | `<CPLX_k>` for the nearest bucket; the reranker rewards measured complexity close to the slider value |
| Style | \~10 + Auto | `<STYLE_*>`; Auto = `<STYLE_any>` |
| Style strength | 1.0–3.0 | Classifier-free guidance: logits = uncond + g × (cond − uncond) |
| Surprise | 0–100% | Twist budget + surprisal-targeted sampling (below) |
| Loop | on/off | `<LOOP>` + a reranker term for last → first closure |
| Key, mode | any | Mode token; the key is only a transposition at output |
| Locks | per chord | Infilling objective: locked chords go in the prefix, unlocked spans are `MASK_k` |
| Seed | int | Fixes the result, so a progression can be recalled |

**Surprise: twists that resolve**

Raw temperature makes everything slightly weird. Instead, keep most chords idiomatic and place a few deliberate twists.

1. Map the slider to a twist budget k: 0% → 0, 25% → 1, 50% → 1–2, 75% → 2, 100% → 3 (scaled for progressions longer than 8 chords).
2. Pick k positions, never the first chord and never a locked one. Prefer the second half of the bar and the chord before the loop point.
3. At non-twist positions, sample with nucleus p = 0.9 and temperature 0.9.
4. At twist positions, restrict sampling to whole chords whose surprisal (−log p under the model) falls in a target band, starting at 3–6 nats. Tune the band from the validation data: the 80th–97th percentile of real chords' surprisal.
5. Resolution check: the chord after a twist must have a surprisal below the median. If it fails, retry that candidate up to 3 times, then drop it.

**Reranker score** (weights in `config/rerank.json`, all features normalised to 0–1)

| Term | Default weight | Meaning |
| --- | --- | --- |
| Model log-likelihood per chord | 1.0 | Idiomatic overall (excluding twist positions) |
| Voice-leading cost | −0.6 | Total semitone movement between voicings (from the voicing engine) |
| Tension arc | 0.5 | Rewards build then release; a tension score per chord from function, extensions and distance from tonic |
| Loop closure | 0.8 | When Loop is on: probability of last → first |
| Complexity match | 0.8 | −\|measured − slider\| |
| Surprise match | 0.6 | Number of high-surprisal chords vs the twist budget |
| Variety | 0.4 | Distinct chords / length; penalises the same bigram twice |
| Cliché penalty | −0.5 | Exact match with the top 200 corpus progressions; switched off at complexity 1 |
| Memorisation penalty | −1.0 | A run of 6+ chords identical to a training section (Bloom filter shipped with the model) |
| Session history | −0.4 | Similarity to the last 20 progressions generated in this session |

**Hard filters** (a candidate is dropped): wrong length; malformed chord; more than 2 identical chords in a row; fewer than min(3, n) distinct chords when n ≥ 4; a locked chord changed.

**Learning from the user.** The device has Like / Nah / Keep buttons. Ratings are logged locally to `ratings.jsonl` (features + rating), and each user's own ratings tune only their own copy: the shipped model stays unbiased (ADR 0027).

**Live next-chord prediction.** In any-key and follow modes, the same model runs a single forward pass over the last 8 played chords plus the controls to suggest the next chord. The budget is 10 ms (prefill with a cache). If it misses the budget, the Markov table answers instead.

## Voicing engine

The voicing engine turns each `Chord` into MIDI notes. It is deterministic C++ (`engine-cpp/voicing`): it generates candidate voicings per chord, then picks the best path through the whole progression with dynamic programming (Viterbi), so the voice leading is planned across all the chords, not one at a time.

**Voicing styles (user parameter)**

| Style | Definition |
| --- | --- |
| Close | All chord tones within an octave, any inversion |
| Open | Close voicing with the second voice from the top raised an octave (spreads to about 1.5 octaves) |
| Drop 2 | Close 4-note voicing, second voice from the top dropped an octave |
| Drop 3 | Close 4-note voicing, third voice from the top dropped an octave |
| Drop 2+4 | Second and fourth voices from the top dropped an octave |
| Shell | Root + 3rd + 7th (or root + 7th + 3rd) |
| Rootless A / B | Bill Evans-style 3-5-7-9 (A) and 7-9-3-5 (B) forms, from the bottom up; the bass voice plays the root. *Either choice alternates A and B by voice leading, as pianists do (ii in one form, V in the other); the chosen form is preferred slightly (ADR 0009).* |
| Quartal | Stacked 4ths from a chord tone (So What voicing on minor chords) |
| Spread | Left hand root + 5th or 10th, right hand guide tones + extensions, over 2.5 octaves |
| Upper structure | Triad on top of a shell for altered and extended dominants (e.g. D/C7 for C13♯11) |
| Auto | Chosen per chord by the Viterbi cost, from the styles allowed at the current complexity |

**Which notes to keep when a chord has more tones than voices**

Priority: 3rd and 7th (guide tones) > altered tensions > other extensions > root (dropped first when the bass voice plays it) > 5th (dropped first overall). Avoid the natural 11 against a major 3rd, unless the chord is sus. Use a natural 13 instead of a 6 on dominants.

**Viterbi cost between consecutive voicings**

- Total semitone movement across voices, matched by the Hungarian algorithm (weight 1.0)
- Top-voice leap: 0 if within 2 semitones, rising steeply beyond 4 (weight 0.8). The "Melodic top" toggle raises this weight to 3.0, so the top voice forms a stepwise line.
- Range penalty outside the user's range (default MIDI 48–79 for chords, 28–52 for bass)
- Low-interval limits: no interval narrower than the standard limits in the low register. Starting table: minor 2nd not below E3, major 2nd not below E♭3, minor 3rd not below C3, major 3rd not below B♭2, 4th not below A2, 5th not below B♭1. Configurable.
- Parallel 5ths and octaves between the outer voices: a small penalty only (this is not counterpoint class)
- Style preference: a bonus for the selected style; in Auto, a bonus that matches complexity (shells and drop 2 at 3, rootless and upper structures at 4–5)

**Inversions and the bass line** *(added 2026-12-12 ADR 0009)*. The upper voices already take whatever inversion leads most smoothly. On top of that:

- **Voice leading** (0–200 %, default 100): weight on movement between chords. Lower values let the register win over smoothness; higher values keep the hand still.
- **Root position** (toggle, default off): upper voices always with the root lowest (the "mechanical" sound, for stabs and EDM).
- **Bass inversions** (0–100 %, default 50): chords without a written slash bass may put the 3rd, 5th or 7th in the bass when that makes a smoother line (C G/B Am, Canon's descending bass, I IV/I I V7/vii I). Rules: a 5th in the bass is passing or held (pedal), a 7th resolves down by step, and neither opens the progression. Written slash basses are always kept. The chord name shows the bass actually played.
- **Per-chord overrides**, saved with the progression like locks: bass tone (auto / root / 3rd / 5th / 7th) and inversion shift (±1–4 from what the planner chose; the neighbouring chords are re-planned around it).

**Other parameters:** number of voices (3–6), density (drop optional tones), register centre, spread width, bass mode (root / alternating root-5th / walking / pedal / off), bass on a separate MIDI channel (default channel 2) so it can drive a different instrument.

**Tests:** golden files for 50 standard progressions (ii–V–I in all styles, rhythm changes, the first 8 bars of a blues, Autumn Leaves-style cycles). Check every output against the hard rules above, and check that the voicing of any `Chord` contains all its required tones.

## Rhythm and performance engine

The rhythm engine turns voiced chords into timed MIDI events. Patterns are data (JSON step grids), and swing, strum and humanise are applied as transforms at playback, so every one of those knobs reacts instantly while playing. The code lives in `engine-cpp/rhythm`.

**Pattern format**

A pattern is a grid of 16 steps per bar (or 12 or 24 for triplet feels). Each step has: hit probability (0–1), velocity (0–127 or an accent level), length in steps, which voices sound (all / upper / top / bass / chord-without-bass), and a tie flag. Patterns live in `presets/patterns/*.json`, with a schema in `schemas/pattern.schema.json`.

**Built-in patterns (v1)**

Sustain (one hit per chord) · Pulse quarters · Pulse 8ths · Charleston · Two-feel (bass on 1 and 3, chords on 2 and 4) · Anticipation (and-of-4 push) · Neo-soul lazy push · House offbeat stabs · Reggae skank · Bossa comp · Gospel shout · Broken chord (bass, then chord) · Arp up / down / up-down / random / as-played · Guitar strum (down-up 8ths and 16ths)

**Harmonic rhythm** decides where chords change, separately from the pattern. *Since ADR 0010 the model chooses chord lengths by default (constrained to whole bars, at least a beat each when possible; Bars: auto picks a bar count from the Pace control), and systems without lengths sample real notated patterns from the data.* Modes: Even (each chord gets bars / n), Long-short (2:1 alternating), Model (use the model's `DUR` tokens when present), Custom (per-slot length in beats, edited in the UI).

**Playback transforms**

| Parameter | Range | Behaviour |
| --- | --- | --- |
| Swing | 50–75% | Delays every second step of the swing grid; the grid is 8ths or 16ths |
| Syncopation | 0–100% | Probability per chord change of anticipating it by an 8th or a 16th (tied over the barline); also moves on-beat pattern hits to the offbeat with half that probability |
| Strum time | 0–120 ms | Spread between the lowest and highest note of a hit |
| Strum direction | down / up / alternate / random | Alternate = down on beats, up on offbeats, like a guitarist |
| Strum curve | −1 to +1 | Accelerating, linear or decelerating spread across the notes |
| Humanise timing | 0–25 ms | Gaussian offset per note, clamped so notes never cross the next step |
| Humanise velocity | 0–20 | Gaussian offset per note |
| Velocity | 1–127 + accent depth | Accents from the pattern; top voice +6 by default |
| Dynamics | flat / build / swell / fade | A velocity curve over the whole progression |
| Gate | 5–100% + legato | Note length relative to its step length |
| Density | 0–100% | Scales hit probability; at 0 only downbeat hits remain |
| Variation | 0–100% | Changes the pattern a little on each repeat (below) |
| Sustain pedal | on/off | Sends CC64 at chord changes instead of holding notes |

**Variation** works per loop repeat, seeded by (seed, loop index), so a recording replays exactly. With probability scaled by the variation amount it can: drop a hit, add a ghost hit at half velocity, move a hit by one step, change the inversion of one chord, or play a turnaround on the last two beats of the loop. A turnaround is a passing chord or a tritone sub, generated by the model through infilling. It only happens above 60% variation and when Loop is on.

**Timing rules**

- All event times come from the host's PPQ position and tempo, sample-accurate within each audio block. Nothing drifts against the transport.
- Each step's events are rendered from the active pattern into a preallocated buffer. Swing, strum, humanise and gate are applied in the audio callback with no allocation.
- When the transport jumps or loops, recompute from the new position. Send note-offs for every sounding note on stop, on a jump and on a progression change (no stuck notes, ever).

## Plugin

> **v1 = Max for Live device (ADR 0004).** A C++ Max external links `engine-cpp` and renders MIDI for windows of Live's transport time; `live.*` objects provide the automatable parameters (same stable IDs); state is stored with the device. The `.amxd` is a MIDI effect placed before an instrument on the same track, so no routing workaround is needed. A Live 12 MIDI Generator variant writes progressions into clips. The JUCE-specific material below (formats, routing, JUCE UI) is the plan for the post-M9 extension; play modes, key zones, expression, parameters and model-runtime rules apply to the device unchanged.

The plugin is a JUCE 8 project (`plugin/`) that links the C++ engine and the exported model. It outputs MIDI only, and must never glitch, block or leave a note hanging.

**Formats and DAW routing**

| Format | Built as | Why |
| --- | --- | --- |
| VST3 | Instrument with MIDI output and a silent stereo bus | Ableton Live does not load VST3 MIDI effects |
| AU (macOS) | MIDI effect (`aumi`) | Logic only takes MIDI from AU MIDI FX |
| Standalone app | Sends to a virtual MIDI port | Useful with any DAW and for live use |
| CLAP | Later, via clap-juce-extensions | Stretch goal |

Ableton setup, to document in the README with screenshots: put the plugin on MIDI track A, create MIDI track B with a synth, and set B's **MIDI From** to track A with the plugin selected in the second chooser. Set B's monitoring to **In**. Write a Live 12 template set (`.als`) that is already routed, as a deliverable.

Report zero latency. Process MIDI in `processBlock` using the host's `AudioPlayHead` position.

**Play modes**

| Mode | Input | Output |
| --- | --- | --- |
| Slot | Keys from C3 upward trigger chord slots 1–16 (chromatic, or white keys only) | That slot's chord; hold = the pattern plays in sync, tap = one hit |
| Any-key | Any note in the chord zone | A chord built on that root, picked by the model to fit the key, style, complexity and the last chords played |
| Sequencer | Host transport | The progression plays with the pattern, looping; keys can still override |
| Follow | Chords you play yourself | Passed through; the UI shows the model's suggested next chords, and a footswitch key plays the top suggestion |

**Key zones (defaults, all remappable)**

- C1–B1: key switches. C1 = re-roll unlocked, D1 = next alternative, E1 = previous alternative, F1 = lock/unlock the current chord, G1 = toggle latch, A1 = panic (all notes off).
- C2–B2: bass override. The held note becomes the bass of the chord (live slash chords).
- C3 and up: the chord zone for slot and any-key modes.

**Expression**

- Velocity → voicing spread and brightness (configurable target; off = velocity only)
- Mod wheel (CC1) → tension: upgrades the sounding chord step by step (triad → 7th → 9th → 13th → altered), with a fixed, deterministic upgrade table per quality
- Pitch bend down → tritone sub of the current chord if it is a dominant; bend up → secondary dominant of the next chord. Applied at the next chord change, not mid-note.
- Sustain (CC64) in → latch while held

**Parameters.** Every control in the Sampling, Voicing and Rhythm sections is a host-automatable parameter in an `AudioProcessorValueTreeState`, with stable IDs (`cplx`, `surprise`, `swing`, …) that never change after the first release. The progression, locks, alternatives, seed and model version are saved in the plugin state. A project reopens with the same chords even if the model is updated later.

**Model runtime**

- Load the `.onnx` file and vocabulary from the plugin bundle's resources. Run inference on a background thread (`juce::ThreadPool`), never on the audio or message thread.
- Hand results to the audio thread through a lock-free single-producer single-consumer queue or an atomic pointer swap of an immutable progression object. The audio thread never waits.
- ONNX Runtime risk: two plugins in one host loading different ORT versions can clash. Prefer static linking with hidden symbols. If that proves painful, write a hand-rolled C++ forward pass for this small model (decision 5: that is what sus does, ADR 0007).
- If the model fails to load, fall back to the Markov table and show a warning in the UI.

**UI (v1)**

- Top bar: key, mode, style, complexity, surprise, chord count, Loop, a big Generate button, undo/redo of generations.
- Chord strip: one card per chord showing the symbol (D7/F♯), the Roman numeral (V7/V), a lock toggle, re-roll, and dots for alternatives. Click to audition, drag to reorder. The card that is playing lights up.
- Keyboard view: the current voicing and the key-zone layout.
- Tabs: Voicing, Rhythm, Performance (modes, zones, expression), Model (style strength, rerank weights, ratings).
- Thumbs up/down and Keep on the progression; these feed `ratings.jsonl`.
- Drag-to-DAW: a handle that drags the progression as a `.mid` file (written to a temp folder) into a clip.
- Resizable, at 100–200% scale. Agree the look with a static mock-up before building it.

## Prototype test harness

A local web page lets you hear and rate model output inside Ableton long before the plugin exists. It plays into Ableton through a virtual MIDI port, and it remains the main tuning tool even after the plugin ships.

- **Server:** FastAPI (`harness/server`). It loads the current checkpoint in PyTorch and the C++ engine through pybind11 bindings (`engine-cpp/python`), so the voicing and rhythm code is the same as in the plugin. Before M5, a simple Python close-voicing stub stands in.
- **Page:** Vite + TypeScript (`harness/web`). The same controls as the plugin (as far as built), a chord strip with locks, Generate and A/B buttons, and a rating widget.
- **MIDI:** WebMIDI in Chrome sends to the IAC Driver (macOS) or loopMIDI (Windows). Notes are scheduled with a 100 ms lookahead from `performance.now()`. The page has its own tempo and does not sync to Live.
- **Blind A/B mode:** plays two progressions from different systems at matched settings in random order, and the listener picks one. This drives the success criterion in Product vision.
- **Listening packs:** `make listen PACK=m3` writes a set of progressions (JSON + `.mid` files) and opens it in the page in a queue. Ratings are appended to `ratings.jsonl` with the full settings, the seed and the model version.
- Start with `make harness`. Document the IAC/loopMIDI setup in the README.

## Evaluation

Every milestone that changes the output is judged on three things: automatic metrics, hard musical invariants, and the listener's ears. The ears win any disagreement.

**Automatic metrics (`make eval`, on the test split and on 1,000 generated progressions per setting grid)**

| Metric | Target |
| --- | --- |
| Test perplexity (next-token) | Lower than the Markov baseline |
| Infilling accuracy (exact chord, masked positions) | Report; track over time |
| Complexity monotonicity | Mean measured complexity rises strictly from slider 1 to 5 |
| Surprise calibration | Mean high-surprisal chords per progression within ±0.5 of the twist budget |
| Distinct-n (chord 2- and 3-grams across 1,000 samples) | Higher than the baseline at equal likelihood |
| Memorisation rate (6+ chord runs copied from training) | Under 2% |
| Loop closure rate (Loop on) | Over 95% |
| Style accuracy (a small classifier trained on the labels) | Over 70% for jazz, pop and gospel |
| Latency, 64 candidates × 8 chords, laptop CPU | Under 150 ms (p95) |

**Hard invariants (unit and property tests, must always hold):** correct length; locked chords unchanged; a valid key-relative chord grammar; every voicing contains its required tones and stays within the low-interval limits and the range; no stuck notes after stop/jump/change; identical output for identical (model, settings, seed).

**Listening tests.** A listening pack has 40 progressions: 8 per complexity level, across 4 styles, at surprise 0%, 50% and 100%. The listener rates each 1–5 and can add a word ("cheesy", "lost", "keeper"). Summarise the results (mean per bucket, comments, worst five) before tuning anything.

## Build history

The project was built in ten milestones, in two tracks that met at the device:

```
M0 Setup --+--> Model track:  M1 Data -> M2 Baseline -> M3 Transformer -> M4 Controls --+
           |                                                                            |
           +--> Engine track: M5 Voicing -> M6 Rhythm ----------------------------------+--> M7 Device -> M8 Play + UI -> M9 Hardening
```

| Milestone | What it delivered |
| --- | --- |
| M0 Setup | Monorepo, CI, the `Chord` type and tokenizer in Python and C++ against shared golden fixtures |
| M1 Data | `make data`: the corpora, parsing, key detection, de-duplication, the data report |
| M2 Baseline | The Markov model and the web listening harness |
| M3 Transformer | The harmony transformer, constrained sampling, infilling around locks, the C++ forward pass |
| M4 Controls | Complexity, surprise, style, loop closure and the reranker, tuned against real music |
| M5 Voicing | The voicing engine: styles, voice leading, inversions and the bass line |
| M6 Rhythm | Patterns, harmonic rhythm, push, feel, swing, strum, humanise |
| M7 Device | The Max external and the Max for Live device: sync, state, slot and sequencer modes |
| M8 Play + UI | Progression, any-key and follow modes, key zones, expression, the panel, → Clip and .mid |
| M9 Hardening | Personal taste, favourites, performance checks, packaging, the user guide, the name |

Musical quality was judged by ear: every milestone that changed the output ended with a
listening pack (see Evaluation) that was rated before tuning went further.

**Stretch goals:** a learned voicing model trained on piano MIDI, reharmonising a melody the
user plays, a learned groove model, an Ableton Live 12 MIDI Generator version, and the JUCE
plugin (VST3/AU) for other DAWs.

## Decisions

Some docs refer to these by number.

| # | Decision | Answer |
| --- | --- | --- |
| 1 | Primary OS | macOS and Windows packages from every release (ADR 0033) |
| 2 | Licensing | Open source: code under MIT; the trained model under CC BY-NC-SA 4.0, because of its training data (see [MODEL_LICENSE.md](../MODEL_LICENSE.md)) |
| 3 | Gated sources | Only openly downloadable sources; anything needing an account is skipped |
| 4 | Cloud GPU training | None needed: the model trains locally in about 9 hours on an M3 Pro |
| 5 | Inference runtime | A hand-written C++ forward pass instead of ONNX Runtime (ADR 0007) |
| 6, 7 | UI | A Max for Live panel first (ADR 0004, 0025); the JUCE UI comes with the plugin |
| 8 | Name | sus (ADR 0031) |
| 9 | Reharmonising a played melody | Later (stretch goal) |

## Risks

| Risk | Effect | Mitigation |
| --- | --- | --- |
| Dataset noise (wrong keys, bad charts) | Model learns rubbish | Key-confidence filter, de-duplication, the data report, weighting the clean sources (iReal, Billboard, Hooktheory) higher |
| Pop clichés dominate | Boring output | De-duplication cap, the cliché penalty, style tokens, guidance, surprise targeting |
| Jazz under-represented | Weak complexity 4–5 | Up-weight jazz sources, an optional jazz fine-tune, rule-based reharm passes as a fallback |
| Dataset licences forbid commercial use | Cannot sell without retraining | Decision 2: the model is non-commercial; data adapters stay separate per source separate per source so the model can be retrained on a cleared subset |
| Inference too slow on CPU | Laggy re-rolls | Smaller model, int8, KV cache, fewer candidates, Markov fallback |
| ONNX Runtime clashes with other plugins | Host crashes | Static linking with hidden symbols, or a hand-written forward pass (decision 5) |
| Ableton routing confuses users | Bad first impression | Template set, README with screenshots, standalone app as an alternative |
| Timing drift or stuck notes | Unusable live | Sample-accurate PPQ scheduling, note-off bookkeeping, property tests, a 10-minute drift test |
| Scope creep | Never ships | Milestone gates; stretch goals waited until M9 was done |
