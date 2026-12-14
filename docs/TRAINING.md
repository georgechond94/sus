# Training the model

The repository has everything that produced the released model: the dataset downloads, the
cleaning pipeline, the tokenizer, the transformer, training and export. It does not include the
trained files. You can use the released ones or train your own.

## Use the released model

Each model is a release asset, `sus-model-<n>.tar.gz`, on a release tagged `model-<n>`. Unpack
it at the repository root; it fills `artifacts/` with what `make package` and
`make device-install` need:

```sh
gh release download model-1 --repo georgechond94/sus --pattern 'sus-model-*.tar.gz'
tar -xzf sus-model-1.tar.gz
make package          # dist/sus-<version>-macos.zip
```

The model is under CC BY-NC-SA 4.0 ([MODEL_LICENSE.md](../MODEL_LICENSE.md)).

## Train your own

You need about 3 GB of disk, and time: the released model took **8.7 hours on an Apple M3 Pro**
(MPS). A recent NVIDIA GPU is faster (CUDA is picked up automatically); a CPU-only machine is
much slower. Training on the same data puts your model under the same licence terms: the
datasets include non-commercial ones (see [ml/data/SOURCES.md](../ml/data/SOURCES.md)).

```sh
make setup
make data              # download the datasets (hash-checked) and build data/processed/
make rhythm-table      # harmonic-rhythm patterns
make baseline          # the Markov model
make markov-export     # the device's fallback table
make train TRAIN_ARGS="--steps 9000 --warmup 900 --eval-every 500"   # the released settings
make index             # memorisation and cliché indexes for the reranker
make export            # weights for the C++ engine, checked against PyTorch
make package           # or: make device-install, to try it in Live on this machine
```

- `make train` logs to TensorBoard (`runs/base`) and writes checkpoints and a model card to
  `artifacts/model/base/`. Try `TRAIN_ARGS="--sample 0.01 --steps 300"` first: a smoke run of a
  few minutes that checks the whole pipeline.
- `make export` takes `CHECKPOINT=` (default `artifacts/model/base/best.pt`).
- GPU training is not bit-for-bit reproducible, so your model will score about the same as the
  released one, and sound like it, without being identical.
- `make model-bundle` packs your model the way the releases do.

The design behind each step is in [DESIGN.md](DESIGN.md) (Data pipeline, Transformer model)
and in decisions [0005](decisions/0005-data-pipeline.md) and
[0006](decisions/0006-training-setup.md).
