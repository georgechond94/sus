# 0031. The name: sus

Date: 2026-12-14 · Status: accepted (decision 8)

## Context

`chordgen` was a working name. The brief: sleek, a bit funny, still cool. The shortlist
was sus, Big Chord Energy, Chordial, Voicemail, Tritone and Changes; **sus** won: a
suspended chord, and slang for suspicious. A web search found no plugin or Max for Live device with
that name.

## Decision

- **Renamed, everything a user sees:**
  - the device `sus.amxd` and its folder `sus`;
  - the external `sus~` / `sus~.mxo`;
  - the scripts `sus_strip.js`, `sus_keys.js`, `sus_clip.js`;
  - `sus-data`, the zip `sus-<version>-macos.zip`, and the Live library folder;
  - `~/Library/Application Support/sus` and `~/Music/sus` (files `sus-….mid`);
  - the device description and the messages.
- **Kept:**
  - the repository and the internal code names: the `chordgen` namespace, the
    `chordgen_engine` library and the test binaries;
  - the device's hidden state parameter, `chordgen state` (`pattr chordgen_state`), which is
    on the frozen list (ADR 0026). Users never see it, and renaming it buys nothing.
  - The parameter IDs, which are frozen.
- **The user's files come across once.** The first time sus has no ratings or favourites of
  its own, it copies `ratings.jsonl`, `favourites.jsonl` and the archived `ratings-*.jsonl`
  from `Application Support/chordgen`:
  - The originals stay where they are.
  - Data files (the model, the tables) are not copied.
  - After that the old folder is ignored, so a taste reset can't bring old ratings back.
  - The Max window says how many files were copied.
- A new external name also means Live loads the new engine without a restart, the first time.

## Consequences

- Old Live sets point to `chordgen.amxd`. They keep working while the old `chordgen` folder
  stays in the User Library. To move a set to sus, replace the device; the settings are not
  carried over.
- Mutation results: the copy-across rules, 6 mutants, all caught.
