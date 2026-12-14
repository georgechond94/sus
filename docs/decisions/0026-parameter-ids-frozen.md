# 0026. Parameter IDs frozen

Date: 2026-12-14 · Status: accepted

## Context

The spec freezes parameter IDs at the end of M8. Live sets store the device's parameters, and
automation and MIDI mappings point at them. The engine's saved state stores each parameter by
ID, and an enum's choice by its position in the list.

## Decision

`tests/golden/params_frozen.json` lists the 48 engine parameters, each with:
- its ID;
- its Live name;
- its kind and range;
- for enums, its options in order.

It also lists the Live names of the device-only controls (Generate, Re-roll, Roman first,
Panel tab, and the hidden state blob).

`ml/device/test_params_frozen.py` enforces the freeze:
- no frozen entry may change, move or disappear;
- a new parameter is appended to the fixture in the same change;
- an enum may gain options at the end only, with its range growing to match.

Defaults are not frozen; changing one does not break a saved set.

Changing a frozen ID is a breaking change for saved sets and MIDI mappings.

## Consequences

- Mutants tried, all caught:
  - a renamed label;
  - reordered enum options;
  - a changed range;
  - an option added without updating the range;
  - a renamed ID.
- The device's tab names can still change, because only the tab's index is saved.
