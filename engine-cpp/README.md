# engine-cpp: C++20 engine (no JUCE)

Used by the Max for Live device and, through pybind11 bindings, by the Python side and the
listening harness.

| Path | Contents |
| --- | --- |
| `core/chord.hpp` | `Chord` (trivially copyable, canonical by construction), `ExtensionSet`, `Key`, `Mode` |
| `core/format.hpp` | Chord symbols and Roman numerals (UTF-8) |
| `core/tokenizer.hpp` | `Vocab` (hash-checked), fixed token layout (`tok::`), encode/decode |
| `core/json.hpp` | JSON I/O for the core types (nlohmann/json) |
| `core/sha256.hpp` | SHA-256 for vocab and model hashes |
| `generator/` | Transformer forward pass, constrained sampling, reranking, taste, Markov fallback |
| `voicing/` | Voicing styles, voice leading, inversions and the bass line |
| `rhythm/` | Patterns, harmonic rhythm, push, feel, swing, strum, humanise |
| `device/` | The real-time device core: player, parameters, state, undo, favourites |
| `max/` | The Max external `sus~` |
| `python/` | pybind11 bindings |
| `tools/` | Model parity check, device smoke test, `make bench` |
| `tests/` | Catch2; reads the shared fixtures in `../tests/golden/` |

```sh
cmake -S engine-cpp -B engine-cpp/build -G Ninja && cmake --build engine-cpp/build
ctest --test-dir engine-cpp/build --output-on-failure
```

Rules: nothing reachable from the audio thread allocates, locks or does I/O. Formatting and JSON
allocate and are for the UI and background threads only.
