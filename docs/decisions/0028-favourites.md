# 0028. Favourites

Date: 2026-12-14 · Status: accepted

## Context

Keep was a strong Like for the taste (ADR 0027). A kept progression should also be easy to get
back later, and it should survive "Reset my taste".

## Decision

- **Saving.** Keep also saves the progression to
  `~/Library/Application Support/chordgen/favourites.jsonl`, one progression per line in the
  golden chord format, durations included. Keeping the same progression again adds nothing.
  - The file is separate from `ratings.jsonl`, so resetting the taste keeps favourites.
- **Model tab.**
  - A menu lists the favourites, newest first, each named in the device's current key.
  - Choosing one brings it back as the progression, with no locks and no alternatives. Undo
    goes back to the one before.
  - Remove deletes the favourite chosen. The file is rewritten through a temporary file and a
    rename, so a crash leaves either the old file or the new one.
  - When the menu is rebuilt, the choice is forgotten, so Remove can't hit a different item.
- A broken line in the file is skipped, not fatal.

## Consequences

- **A bug the tests caught:** the loader iterated `parse(text).at("chords")`. In C++20 the
  parsed document is destroyed before the loop runs (a range-for over a member of a
  temporary), so nothing loaded. The document is now kept in a variable, and the codebase has
  no other loops like it.
- **Mutation results:** 10 mutants, all caught. They cover:
  - duplicates;
  - newest-first indexing for recall and remove;
  - Like versus Keep;
  - undo after a recall;
  - locks and alternatives reset on recall;
  - saving after a remove;
  - recall out of range.
- The menu's wiring is unit-tested, including forgetting the choice on a rebuild. How it looks
  needs checking in Live.
