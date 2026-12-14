# 0030. Packaging: a drag-in folder with its data, user files apart

Date: 2026-12-14 · Status: accepted

## Context

Until now the device worked only through `make device-install`: the data was copied to
`~/Library/Application Support/chordgen`, and the device to Live's User Library. Someone else
needs a single download that works when unpacked, and an update must not lose their ratings or
favourites.

## Decision

- **Package.** `make package` builds `dist/chordgen/` and zips it as
  `dist/chordgen-<version>-macos.zip` (about 47 MB). The folder holds:
  - `chordgen.amxd`;
  - `chordgen~.mxo`, a universal binary (arm64 + x86_64), ad-hoc signed;
  - the three scripts;
  - `chordgen-data/`: the model, the Markov table, the rhythm table and the patterns;
  - `README.md` (from `docs/USER-GUIDE.md`) and `THIRD-PARTY.md`, with the licences of the
    two libraries that ship.
- **Where things are read and written** (`device/paths.hpp`, unit-tested):
  - The model and tables come from `chordgen-data` beside `chordgen~.mxo`, found with `dladdr`.
    If that folder isn't there (a developer install), they come from Application Support.
  - The user's ratings and favourites are always in Application Support, so replacing the
    folder keeps them.
  - With no data in either place, the Max window says what to fix.
- **The device isn't frozen.** Freezing is a Max-editor action that can't be scripted from our
  generator. It would also put 58 MB of data inside the `.amxd`, with every set that uses the
  device. Max finds the external and the scripts beside the device in its folder, as the
  developer install already relies on.
- **No Apple signing or notarisation.** Notarisation needs a paid Apple Developer account, and
  this is a personal project (decision 2). A downloaded copy is quarantined, so the README's
  install step removes the quarantine with one `xattr` command. If the device is ever shared
  widely, notarise it instead.
- **`make package-check`** unzips the package into a new folder and checks it with
  `ml/device/package_check.py`:
  - every required file is there;
  - no user files or `.DS_Store` are included;
  - the device names each script;
  - both CPU slices are present;
  - the signature verifies.

  It then runs the headless smoke tool on the unzipped data: the model loads and generates.

## Consequences

- If "Collect All and Save" copies the `.amxd` into a project, the copy still finds its data
  in Application Support only after a developer install. Keep the device in the User Library.
- Mutation results: 4 of 4 caught in the path rules (bundled first, the right folder level, a
  user folder without data, no home). 4 tests cover the package checker.
