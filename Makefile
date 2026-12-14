# chordgen: top-level entry points. Run `make help`.
SHELL := /bin/bash
.DEFAULT_GOAL := help

BUILD_DIR ?= engine-cpp/build
BUILD_TYPE ?= Debug
CXX_SOURCES := $(shell find engine-cpp -path '*/build*' -prune -o \( -name '*.cpp' -o -name '*.hpp' \) -print 2>/dev/null)

.PHONY: help setup lint fmt test test-py test-cpp cpp cpp-gcc golden golden-check demo \
        data key-model data-report baseline rhythm-table harness listen train index markov-export model-bundle \
        device device-install export bench package package-check

help: ## Show this help
	@grep -E '^[a-zA-Z_-]+:.*?## ' $(MAKEFILE_LIST) | awk 'BEGIN {FS = ":.*?## "}; {printf "  %-14s %s\n", $$1, $$2}'

setup: ## Install the Python env (uv) and configure the C++ build
	uv sync
	cmake -S engine-cpp -B $(BUILD_DIR) -G Ninja -DCMAKE_BUILD_TYPE=$(BUILD_TYPE)

lint: ## ruff, mypy --strict, clang-format check
	uv run ruff check .
	uv run ruff format --check .
	uv run mypy
	uv run clang-format --dry-run --Werror $(CXX_SOURCES)

fmt: ## Auto-format Python and C++
	uv run ruff check --fix .
	uv run ruff format .
	uv run clang-format -i $(CXX_SOURCES)

test: test-py test-cpp ## All unit, property and golden tests

test-py: ## Python tests (pytest + hypothesis)
	uv run pytest

cpp: ## Build the C++ engine and tests
	@test -f $(BUILD_DIR)/CMakeCache.txt || cmake -S engine-cpp -B $(BUILD_DIR) -G Ninja -DCMAKE_BUILD_TYPE=$(BUILD_TYPE)
	cmake --build $(BUILD_DIR)

test-cpp: cpp ## C++ tests (Catch2)
	ctest --test-dir $(BUILD_DIR) --output-on-failure

cpp-gcc: ## Build and test the engine with GCC too (catches what CI's Linux job would)
	cmake -S engine-cpp -B engine-cpp/build-gcc -G Ninja -DCMAKE_CXX_COMPILER=g++-16 -DCMAKE_BUILD_TYPE=Release
	cmake --build engine-cpp/build-gcc
	./engine-cpp/build-gcc/chordgen_tests

golden: ## Regenerate the machine-written golden fixtures (tests/golden/random.json)
	uv run python -m ml.core.golden

golden-check: ## Fail if the generated golden fixtures are stale
	uv run python -m ml.core.golden --check

demo: ## M0 demo: tokenize and display a progression
	uv run python -m ml.core.demo

data: ## Download the corpora (hash-checked) and rebuild data/processed/windows.parquet
	uv run python -m ml.data.download
	uv run python -m ml.data.pipeline

key-model: ## Refit key detection on annotated songs (writes ml/data/key_model.json)
	uv run python -m ml.data.key_eval

data-report: ## HTML report on the processed dataset (data/report.html)
	uv run python -m ml.data.report
	@echo "open data/report.html"

rhythm-table: ## Harmonic-rhythm patterns from the timed data (for Markov and the fallback)
	uv run python -m ml.data.rhythm_patterns

baseline: ## Train the Markov baseline and report test perplexity (artifacts/markov/)
	uv run python -m ml.baseline.markov train

py-engine: ## Build the C++ engine's Python module (used by the harness and tests)
	cmake -S engine-cpp -B engine-cpp/build-py -G Ninja -DCMAKE_BUILD_TYPE=Release \
	  -DCHORDGEN_BUILD_PYTHON=ON -DCHORDGEN_BUILD_TESTS=OFF -DPYBIND11_FINDPYTHON=ON \
	  -DPython_EXECUTABLE=$$(uv run python -c "import sys; print(sys.executable)") -DPython_FIND_VIRTUALENV=ONLY
	cmake --build engine-cpp/build-py

harness: py-engine ## Build the web page and start the harness on http://localhost:8765
	cd harness/web && npm ci --no-audit --no-fund && npm run build
	uv run uvicorn harness.server.app:app --port 8765

PACK ?= m2
SYSTEMS ?= markov
listen: ## Write listening pack PACK (default m2) and open it in the running harness
	uv run python -m ml.eval.listening $(PACK) --systems $(SYSTEMS) --open

DEVICE_DIR := engine-cpp/build-max/device
DATA_DIR := $(HOME)/Library/Application Support/sus
LIVE_DIR := $(HOME)/Music/Ableton/User Library/Presets/MIDI Effects/Max MIDI Effect/sus
MODEL ?= artifacts/export/model
CHECKPOINT ?= artifacts/model/base/best.pt
export: cpp ## Export CHECKPOINT to MODEL; check C++ and ONNX logits against PyTorch (< 1e-4)
	uv run python -m ml.model.export $(CHECKPOINT) $(MODEL)
	uv run python -m ml.model.export $(CHECKPOINT) artifacts/export/parity.json --parity \
	  --onnx artifacts/export/model.onnx
	$(BUILD_DIR)/chordgen_model_parity $(MODEL)/weights.bin artifacts/export/parity.json

device: py-engine ## Build the Max external and the .amxd (engine-cpp/build-max/device/)
	cmake -S engine-cpp/max -B engine-cpp/build-max -DCMAKE_BUILD_TYPE=Release
	cmake --build engine-cpp/build-max
	mkdir -p $(DEVICE_DIR)
	rm -rf "$(DEVICE_DIR)/sus~.mxo" && cp -R "engine-cpp/build-max/sus~.mxo" $(DEVICE_DIR)/
	uv run python -m ml.device.amxd $(DEVICE_DIR)/sus.amxd

device-install: device ## Install the data (Application Support) and the device (Live User Library)
	mkdir -p "$(DATA_DIR)/patterns"
	cp artifacts/export/markov.json artifacts/rhythm_patterns.json "$(DATA_DIR)/"
	cp presets/patterns/*.json "$(DATA_DIR)/patterns/"
	if [ -f "$(MODEL)/weights.bin" ]; then rm -rf "$(DATA_DIR)/model" && cp -R "$(MODEL)" "$(DATA_DIR)/model"; \
	  else echo "no exported model in $(MODEL): the device will use the Markov fallback"; fi
	mkdir -p "$(LIVE_DIR)"
	rm -rf "$(LIVE_DIR)/sus~.mxo" && cp -R "$(DEVICE_DIR)/sus~.mxo" "$(DEVICE_DIR)/sus.amxd" $(DEVICE_DIR)/sus_*.js "$(LIVE_DIR)/"
	@echo "installed: $(LIVE_DIR)/sus.amxd (Live browser: User Library > Presets > MIDI Effects)"

VERSION ?= $(shell sed -n 's/^version = "\(.*\)"/\1/p' pyproject.toml)
PKG_DIR := dist/sus
PKG_ZIP := dist/sus-$(VERSION)-macos.zip
package: device ## Build the drag-in device folder and zip (dist/): device, external, scripts, data, README
	@test -f "$(MODEL)/weights.bin" || { echo "no exported model in $(MODEL): run make export"; exit 1; }
	rm -rf dist && mkdir -p "$(PKG_DIR)/sus-data/patterns"
	cp -R "$(DEVICE_DIR)/sus~.mxo" "$(DEVICE_DIR)/sus.amxd" $(DEVICE_DIR)/sus_*.js "$(PKG_DIR)/"
	cp -R "$(MODEL)" "$(PKG_DIR)/sus-data/model"
	cp artifacts/export/markov.json artifacts/rhythm_patterns.json "$(PKG_DIR)/sus-data/"
	cp presets/patterns/*.json "$(PKG_DIR)/sus-data/patterns/"
	cp docs/USER-GUIDE.md "$(PKG_DIR)/README.md"
	cp docs/THIRD-PARTY.md "$(PKG_DIR)/THIRD-PARTY.md"
	cp LICENSE "$(PKG_DIR)/LICENSE"
	cp MODEL_LICENSE.md "$(PKG_DIR)/MODEL_LICENSE.md"
	codesign --force --deep --sign - "$(PKG_DIR)/sus~.mxo"
	find "$(PKG_DIR)" -name .DS_Store -delete
	cd dist && ditto -c -k --keepParent --norsrc sus "sus-$(VERSION)-macos.zip"
	@ls -la $(PKG_ZIP)

package-check: ## Unzip the package somewhere new and check it: contents, both CPU slices, signature, a headless run
	cmake --build $(BUILD_DIR) --target chordgen_device_smoke
	rm -rf "$(PKG_CHECK)" && mkdir -p "$(PKG_CHECK)" && ditto -x -k "$(PKG_ZIP)" "$(PKG_CHECK)"
	uv run python -m ml.device.package_check "$(PKG_CHECK)/sus"
	$(BUILD_DIR)/chordgen_device_smoke "$(PKG_CHECK)/sus/sus-data" 4 3 | head -3
PKG_CHECK ?= $(CURDIR)/dist/check

bench: ## Measure the device core on the installed data: generation latency, audio-thread time and allocations
	cmake -S engine-cpp -B engine-cpp/build-rel -DCMAKE_BUILD_TYPE=Release
	cmake --build engine-cpp/build-rel --target chordgen_device_bench
	engine-cpp/build-rel/chordgen_device_bench "$(DATA_DIR)" 30

TRAIN_ARGS ?=
train: ## Train the harmony transformer (about 9 h on an M3 Pro): artifacts/model/base/best.pt
	uv run python -m ml.model.train --run base $(TRAIN_ARGS)

index: ## Corpus indexes for the reranker (memorisation, cliches), from the training split
	uv run python -m ml.model.index

markov-export: ## The Markov fallback table for the device (after make baseline)
	uv run python -m ml.baseline.export_markov artifacts/export/markov.json

MODEL_VERSION ?= 1
model-bundle: ## Pack the exported model and tables for a release: dist/sus-model-$(MODEL_VERSION).tar.gz
	@for f in "$(MODEL)/weights.bin" artifacts/export/markov.json artifacts/rhythm_patterns.json; do \
	  test -f "$$f" || { echo "missing $$f (see docs/TRAINING.md)"; exit 1; }; done
	mkdir -p dist && cp MODEL_LICENSE.md artifacts/MODEL_LICENSE.md
	COPYFILE_DISABLE=1 tar -czf dist/sus-model-$(MODEL_VERSION).tar.gz --exclude '*.onnx' --exclude parity.json \
	  artifacts/export/model artifacts/export/markov.json artifacts/rhythm_patterns.json \
	  artifacts/MODEL_LICENSE.md
	@ls -la dist/sus-model-$(MODEL_VERSION).tar.gz
