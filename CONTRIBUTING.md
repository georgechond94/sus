# Contributing to sus

Thanks for helping. Bug reports, musical feedback ("this voicing sounds wrong in G minor") and
pull requests are all welcome.

## Set up

```sh
brew install ninja cmake        # and uv: https://docs.astral.sh/uv/
make setup
make test                       # must pass before and after your change
make lint                       # ruff, mypy --strict, clang-format
```

`make help` lists every target. To try a change in Live, you need a model (see
[docs/TRAINING.md](docs/TRAINING.md)); then `make device-install` builds the device and
installs it into your User Library. Live loads the external once per session, so restart Live
after rebuilding it.

## Rules the code follows

- **The audio thread never waits.** Nothing reachable from `DeviceCore::process` allocates,
  locks, or touches files or the network. Work goes to the worker thread; results come back
  through lock-free buffers.
- **Everything is seeded.** Every generator function takes an explicit seed, so any
  progression can be reproduced from (model, settings, seed).
- **Python and C++ agree.** The chord format, tokens and display exist in both languages and
  are tested against the same fixtures in `tests/golden/`. A change to any of them changes both
  languages and the fixtures in the same commit. `random.json` is generated (`make golden`):
  never edit it by hand.
- **Parameter IDs are frozen** (`tests/golden/params_frozen.json`, ADR 0026). Saved Live sets
  and MIDI mappings depend on them. Add parameters; don't rename or renumber them.
- **No GPL/AGPL dependencies** in the device or plugin.
- **Tests come with the change**, and they should fail without it. Checking that a test
  catches a deliberately broken version of the code (a quick mutation check) is the habit here.

## Style

- Python 3.12 with uv; ruff and `mypy --strict`; tests next to the code (`test_*.py`),
  hypothesis for properties.
- C++20; clang-format 19 (pinned through uv); warnings are errors; Catch2.
- [Conventional commits](https://www.conventionalcommits.org/), small pull requests.
- A non-obvious decision gets a short record in `docs/decisions/` (copy `0000-template.md`).

## Musical changes

Musical quality is judged by ear. If your change alters what sus plays, say what you listened
to and how it compares; `make listen` writes a listening pack for the web harness
([harness/](harness/README.md)) so the change can be heard side by side.

## Licence

By contributing, you agree that your contribution is licensed under the MIT licence. The
trained model is separate ([MODEL_LICENSE.md](MODEL_LICENSE.md)).
