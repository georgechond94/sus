"""Checks an unpacked device package (`make package-check`, ADR 0030).

Usage: python -m ml.device.package_check <path to the unpacked sus folder>
"""

from __future__ import annotations

import json
import shutil
import subprocess
import sys
from pathlib import Path

REQUIRED = [
    "sus.amxd",
    "sus~.mxo/Contents/MacOS/sus~",
    "sus~.mxo/Contents/Info.plist",
    "sus_strip.js",
    "sus_keys.js",
    "sus_clip.js",
    "sus-data/markov.json",
    "sus-data/rhythm_patterns.json",
    "sus-data/model/weights.bin",
    "sus-data/model/vocab.json",
    "sus-data/model/model_card.json",
    "README.md",
    "THIRD-PARTY.md",
    "LICENSE",
    "MODEL_LICENSE.md",
]
# Never shipped: a user's own files, or build and OS debris.
FORBIDDEN_NAMES = {"ratings.jsonl", "favourites.jsonl", ".DS_Store", "__MACOSX"}


def problems(root: Path) -> list[str]:
    """Everything wrong with the package at `root` (empty when it is fine)."""
    out = [f"missing {rel}" for rel in REQUIRED if not (root / rel).is_file()]
    for p in root.rglob("*"):
        if p.name in FORBIDDEN_NAMES or p.name.startswith("ratings-"):
            out.append(f"must not ship {p.relative_to(root)}")
    patterns = list((root / "sus-data/patterns").glob("*.json"))
    if not patterns:
        out.append("no rhythm patterns in sus-data/patterns")
    # The scripts the device names are all there.
    amxd = root / "sus.amxd"
    if amxd.is_file():
        text = amxd.read_bytes().decode("utf-8", "replace")
        for name in ("sus_strip.js", "sus_keys.js", "sus_clip.js", "sus~"):
            if name not in text:
                out.append(f"the device does not use {name}")
    card = root / "sus-data/model/model_card.json"
    if card.is_file():
        json.loads(card.read_text())  # parses
    binary = root / "sus~.mxo/Contents/MacOS/sus~"
    if binary.is_file() and shutil.which("lipo") and shutil.which("codesign"):  # macOS only
        archs = subprocess.run(
            ["lipo", "-archs", str(binary)], capture_output=True, text=True, check=False
        ).stdout.split()
        for arch in ("arm64", "x86_64"):
            if arch not in archs:
                out.append(f"the external has no {arch} slice (has {archs})")
        sig = subprocess.run(
            ["codesign", "--verify", "--deep", "--strict", str(root / "sus~.mxo")],
            capture_output=True,
            text=True,
            check=False,
        )
        if sig.returncode != 0:
            out.append(f"the external's signature does not verify: {sig.stderr.strip()}")
    return out


def main() -> int:
    root = Path(sys.argv[1])
    found = problems(root)
    for p in found:
        print("package:", p)
    if not found:
        size = sum(f.stat().st_size for f in root.rglob("*") if f.is_file()) / 1e6
        print(f"package ok: {root} ({size:.0f} MB unpacked)")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
