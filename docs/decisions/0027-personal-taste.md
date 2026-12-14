# 0027. Each user's own taste

Date: 2026-12-14 · Status: accepted

## Context

The spec planned to fit the reranker's weights to the author's ratings once there were 200+, and
to ship them, so everyone would get the author's taste. That was dropped. Every install
starts from the unbiased model; Like / Nah / Keep teach that user's own copy; and a reset brings
back the unbiased model. The author is a user like any other: their ratings do not tune the default.

## Decision

- **A layer over the reranker.** The shipped model and its 10 reranker weights never change.
  For each Generate, the composer already scores its 64+ candidates. A per-user term is added
  to those scores before the best four are chosen.
- **What it sees.** `gen::taste_features` gives 180 key-relative numbers per progression, each
  between 0 and 1:
  - complexity, tension arc, variety, and whether it repeats;
  - the shares of sevenths, colour tones (9/11/13), altered chords, minor chords, out-of-key
    roots, inversions and sus chords;
  - how often the root moves;
  - which chord family (major, minor, dominant, diminished, augmented, sus, power) sits on each
    step of the key (12 × 7);
  - which root movement leads to which family (12 × 7).
- **What it learns.** For each rating it takes what the rated progression has more or less of
  than the options it came from. A Like adds that, a Nah subtracts it, and a Keep counts
  double. The options' mean features are logged with each rating as `taste_reference`; a
  rating without one is compared with the mean of everything rated.
  - The weights are that sum divided by (the ratings' weight + 20). The 20 acts like twenty
    ratings of "no opinion", so the taste builds gradually.
  - The fit is order-independent and recomputed from scratch, so it cannot drift or diverge.
- **How strongly it acts.** Each candidate's term is 1.5 × tanh((its score − the pool's mean) /
  0.25). It is bounded and centred, with a maximum spread of 3; the reranker's largest weight is
  1.0. In the test with the sample progressions, the pull grows like this:

  | likes | 1 | 3 | 10 | 30 | 100 |
  |---|---|---|---|---|---|
  | pull | 0.31 | 0.84 | 1.87 | 2.60 | 2.85 |

  With the Markov fallback, the taste orders that fallback's four options in the same way.
- **The profile is the ratings file**, `~/Library/Application Support/chordgen/ratings.jsonl`
  on that computer.
  - It is read at startup; a line that doesn't parse is skipped.
  - Each rating is applied from the next Generate on.
  - Nothing leaves the machine.
- **Reset** (Model tab, "Reset my taste") renames the file to `ratings-<date>.jsonl` next to it,
  so the ratings are archived, never deleted. The device is unbiased again at once.
- **Panel.** The Model tab shows "Your taste: N ratings, influence X%", where X is the ratings'
  weight ÷ (weight + 20).

## Consequences

- **Trained model, simulated users** (each rates the best and worst of the four options for
  one feature; picks measured over 60 fresh seeds, complexity 3):

  | user likes… | 0 ratings | ~10 | ~30 | ~80 |
  |---|---|---|---|---|
  | minor chords | 38% | 52% | 59% | 62% |
  | sevenths | 39% | 45% | 50% | 50% |
  | colour tones | 0% | 0% | 0% | 0% |
  | out-of-key chords | 1% | 2% | 2% | 2% |

  The model's own likelihood of the picks barely moves (mean log-probability −1.77 → −1.90).
- **The limit:** the taste chooses among what the model writes; it cannot invent chords the
  model doesn't offer. At default complexity the model almost never writes colour tones or
  out-of-key chords, so a taste for them shows up only with higher Complexity or Surprise.
  Retraining the model per user would lift this, but from a few hundred ratings it would be
  slow and likely to make the model worse; it is not planned.
- **Not covered:** any-key and follow suggestions are not ranked by taste yet.
- **Mutation results:** 14 mutants, all caught. They cover:
  - Keep weight, the prior, reference vs no reference, centring, the bound;
  - the minor share and move direction features;
  - inverted or ignored taste in the composer, and the fallback order;
  - refitting after a rating;
  - reset deleting the file or keeping the taste;
  - the reference not being logged.
- Replaces the spec's M9 item "rerank weights fitted once there are 200+ ratings".
