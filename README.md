# sus

*Chords that are a little sus.*

sus is a Max for Live MIDI effect for Ableton Live that writes chord progressions and plays
them. A small transformer, trained on the chords of hundreds of thousands of songs, picks the
chords; hand-built voicing and rhythm engines turn them into something you'd actually play. Put
it in front of any instrument, press **Generate**, and hold a key.

- **Writes progressions** by key, mode, style, complexity and surprise. Lock the chords you
  like and re-roll the rest; flip through alternatives; undo anything.
- **Plays them like a musician:** 12 voicing styles with real voice leading, a bass line with
  inversions, 19 rhythm patterns with push, swing, feel, strum and humanise.
- **Five ways to play:** hold a key for the whole progression, one chord per key, follow
  Live's transport, a chord on any root that fits what you just played, or play your own chords
  and get suggestions for the next one.
- **Expression:** the mod wheel adds tension, pitch bend reharmonises, velocity opens the voicing.
- **Learns your taste** from Like / Nah / Keep, on your machine only. Keep saves favourites.
- **Gets out of the way:** write the progression to a Live clip or a `.mid` file.

MIDI out only, so it works with any synth, piano or sampler.

## Install

Download `sus-<version>-macos.zip` or `sus-<version>-windows.zip` from
[Releases](../../releases) and follow the [user guide](docs/USER-GUIDE.md) (it's also the
README inside the zip). You need macOS or Windows (64-bit) and Ableton Live 12 with Max for
Live.

## Build from source

```sh
brew install ninja cmake        # and uv: https://docs.astral.sh/uv/
make setup                      # Python environment + C++ build
make test                       # Python and C++ tests, against shared golden fixtures
make device                     # the Max external and the .amxd (engine-cpp/build-max/device/)
```

The device needs a trained model. Either download the model bundle from a release (see
[docs/TRAINING.md](docs/TRAINING.md#use-the-released-model)) or train your own (about 9 hours on
an Apple M3 Pro), then `make package` builds the same zip the releases ship. `make help` lists
every target.

## How it works

| Path | What |
| --- | --- |
| [ml/](ml/README.md) | Python: data pipeline, Markov baseline, transformer training, evaluation, the device generator |
| [engine-cpp/](engine-cpp/README.md) | C++20 real-time engine: model inference, sampling, voicing, rhythm, the device core and the Max external |
| [harness/](harness/README.md) | A local web page for listening tests (FastAPI + WebMIDI) |
| [tests/golden/](tests/golden/) | Fixtures both languages are tested against |
| [docs/DESIGN.md](docs/DESIGN.md) | The design: chord representation, model, controls, voicing, rhythm, device |
| [docs/decisions/](docs/decisions/) | Why things are the way they are (one record per decision) |

## Licence

- **Code:** MIT ([LICENSE](LICENSE)).
- **Trained model and tables:** CC BY-NC-SA 4.0 ([MODEL_LICENSE.md](MODEL_LICENSE.md)), because
  some of the training data is non-commercial. They are not in this repository; they ship in
  the releases. Music you make with sus is yours.
- **Third-party code in the device:** [docs/THIRD-PARTY.md](docs/THIRD-PARTY.md).

Contributions welcome: see [CONTRIBUTING.md](CONTRIBUTING.md).
