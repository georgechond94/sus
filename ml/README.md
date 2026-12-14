# ml: offline Python side

| Module | Contents |
| --- | --- |
| `core/chord.py` | Canonical `Chord`, `Quality`, `Extension` (normalisation rules: ADR 0002) |
| `core/key.py` | `Key`, `Mode`, `Meter`, `Progression` |
| `core/controls.py` | `Controls`, `Style`, `HarmonicRhythm` |
| `core/format.py` | Chord symbols (`D7/F♯`) and Roman numerals (`V7/V`), display only |
| `core/golden.py` | Generates `tests/golden/random.json` (`make golden`) |
| `core/demo.py` | `make demo` |
| `model/tokenizer.py` | `Vocab` (hash-checked JSON) and `Tokenizer` (encode/decode, strict grammar) |
| `data/` | Dataset download (hash-checked), parsing, key detection, de-duplication, report |
| `baseline/` | Markov baseline and the device's fallback table |
| `model/` | Transformer, training, sampling and controls, reranker indexes, export |
| `eval/` | Metrics and listening packs |
| `device/` | Builds the `.amxd`; the panel's scripts (`js/`); package checks |

`uv run pytest ml` runs the tests. Every public function is typed under `mypy --strict`.
