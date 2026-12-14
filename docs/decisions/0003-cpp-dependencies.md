# 0003. C++ engine dependencies

Date: 2026-12-12 · Status: accepted

## Context

The engine (`engine-cpp/`) must be JUCE-free, unit-testable headless, and later bound to
Python with pybind11. It needs JSON for vocab/model/pattern files and a test framework.
GPL/AGPL dependencies are kept out of the plugin.

## Decision

- **nlohmann/json 3.11.3** (MIT) for all file formats, never used on the audio thread.
- **Catch2 3.7.1** (BSL-1.0) for unit, property and golden tests.
- Both via CMake `FetchContent` with pinned URL + SHA-256, so builds are reproducible and need
  no system packages.
- SHA-256 (for vocab/model hashes) is a small in-repo implementation tested against the
  FIPS 180-4 vectors, rather than pulling in OpenSSL.
- Warnings are errors on our targets only (`-Wall -Wextra -Wpedantic -Wconversion
  -Wsign-conversion -Wshadow -Wold-style-cast`; MSVC `/W4 /WX /permissive- /utf-8`).
- UTF-8 display strings (♭ ♯ ° ø) are written as byte escapes in C++ source.

## Consequences

- All dependencies are permissive; no licence questions for a future commercial path.
- First configure downloads ~10 MB; later builds are offline.
