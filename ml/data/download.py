"""Download the raw corpora into data/raw/ and verify their SHA-256 (see SOURCES.md).

uv run python -m ml.data.download          # skips files that are present and verified
"""

from __future__ import annotations

import argparse
import hashlib
import subprocess
from pathlib import Path

FILES = {
    "choco/choco-v1.0.0.zip": (
        "https://zenodo.org/api/records/7706751/files/smashub/choco-v1.0.0.zip/content",
        None,  # Zenodo does not publish a sha256; size checked instead
        467069896,
    ),
    "hooktheory/Hooktheory.json.gz": (
        "https://github.com/chrisdonahue/sheetsage-data/raw/refs/heads/main/hooktheory/Hooktheory.json.gz",
        "917b7cd58f5f4e07d6c36acf7bfad958c99ee05472dab3555399141094698e0c",
        None,
    ),
    "chordonomicon/chordonomicon_v2.csv": (
        "https://huggingface.co/datasets/ailsntua/Chordonomicon/resolve/main/chordonomicon_v2.csv",
        "9d2f4ccdc876a4e816712f128e4772b2af558c2a2923cce5be3a0364fbad9a8d",
        264198044,
    ),
}


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def ok(path: Path, digest: str | None, size: int | None) -> bool:
    if not path.exists():
        return False
    if size is not None and path.stat().st_size != size:
        return False
    return digest is None or sha256(path) == digest


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--raw", type=Path, default=Path("data/raw"))
    args = ap.parse_args(argv)
    for rel, (url, digest, size) in FILES.items():
        path = args.raw / rel
        if ok(path, digest, size):
            print(f"ok       {rel}")
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        print(f"download {rel}")
        for _ in range(8):  # large downloads get reset; resume until complete
            subprocess.run(
                [
                    "curl",
                    "-sSL",
                    "--retry",
                    "3",
                    "--retry-all-errors",
                    "-C",
                    "-",
                    "-o",
                    str(path),
                    url,
                ],
                check=False,
            )
            if size is None or (path.exists() and path.stat().st_size >= size):
                break
        if not ok(path, digest, size):
            raise SystemExit(f"{rel}: checksum/size mismatch; delete it and retry")
        print(f"verified {rel}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
