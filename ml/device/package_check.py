"""Checks an unpacked device package (`make package-check`, ADR 0030).

Usage: python -m ml.device.package_check <path to the unpacked sus folder>
"""

from __future__ import annotations

import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

REQUIRED = [
    "sus.amxd",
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
FORBIDDEN_NAMES = {"ratings.jsonl", "favourites.jsonl", ".DS_Store", "__MACOSX", "Thumbs.db"}
# The external for each platform: what must be inside it.
MACOS = ["sus~.mxo/Contents/MacOS/sus~", "sus~.mxo/Contents/Info.plist"]
WINDOWS = ["sus~.mxe64"]


def pe_exports(data: bytes) -> tuple[int, list[str]]:
    """The machine type and exported names of a Windows PE image (ValueError if it isn't one)."""
    if data[:2] != b"MZ":
        raise ValueError("not a Windows binary (no MZ header)")
    (pe,) = struct.unpack_from("<I", data, 0x3C)
    if data[pe : pe + 4] != b"PE\0\0":
        raise ValueError("not a Windows binary (no PE header)")
    machine, nsections, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, pe + 4)
    opt = pe + 24
    (magic,) = struct.unpack_from("<H", data, opt)
    if magic != 0x20B:
        raise ValueError("not a 64-bit image")
    export_rva, _ = struct.unpack_from("<II", data, opt + 112)  # data directory 0
    sections = []
    for i in range(nsections):
        sec = opt + opt_size + 40 * i
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, sec + 8)
        sections.append((vaddr, max(vsize, rawsize), rawptr))

    def at(rva: int) -> int:
        for vaddr, size, rawptr in sections:
            if vaddr <= rva < vaddr + size:
                return int(rawptr + rva - vaddr)
        raise ValueError(f"address {rva:#x} is in no section")

    if export_rva == 0:
        return machine, []
    exp = at(export_rva)
    (nnames,) = struct.unpack_from("<I", data, exp + 24)
    (names_rva,) = struct.unpack_from("<I", data, exp + 32)
    names = []
    for i in range(nnames):
        (name_rva,) = struct.unpack_from("<I", data, at(names_rva) + 4 * i)
        start = at(name_rva)
        names.append(data[start : data.index(b"\0", start)].decode("ascii", "replace"))
    return machine, names


def platform_of(root: Path) -> str | None:
    """ "windows" or "macos", from the external the package carries (None: neither)."""
    if (root / "sus~.mxe64").exists():
        return "windows"
    if (root / "sus~.mxo").exists():
        return "macos"
    return None


def problems(root: Path) -> list[str]:
    """Everything wrong with the package at `root` (empty when it is fine)."""
    out = [f"missing {rel}" for rel in REQUIRED if not (root / rel).is_file()]
    platform = platform_of(root)
    if platform is None:
        out.append("missing the external (sus~.mxo or sus~.mxe64)")
    else:
        rels = WINDOWS if platform == "windows" else MACOS
        out += [f"missing {rel}" for rel in rels if not (root / rel).is_file()]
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
    dll = root / "sus~.mxe64"
    if platform == "windows" and dll.is_file():
        try:
            machine, names = pe_exports(dll.read_bytes())
            if machine != 0x8664:
                out.append(f"the external is not x64 (machine {machine:#x})")
            if "ext_main" not in names:
                out.append("the external does not export ext_main")
        except (ValueError, struct.error) as e:
            out.append(f"the external is not a valid Windows DLL: {e}")
    binary = root / "sus~.mxo/Contents/MacOS/sus~"
    tools = shutil.which("lipo") and shutil.which("codesign")  # macOS only
    if platform == "macos" and binary.is_file() and tools:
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
