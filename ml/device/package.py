"""Assembles the drag-in device folder for macOS or Windows (ADR 0030, 0033).

Usage: python -m ml.device.package <out folder> --external <sus~.mxo or sus~.mxe64>
           [--device-dir DIR] [--model DIR] [--zip PATH]

The folder gets the device, its scripts, the external, the model and tables in sus-data, and
the user guide and licences. --zip writes it as a zip with the folder at the top (Windows; on
macOS `make package` zips with ditto after signing the bundle).
"""

from __future__ import annotations

import argparse
import shutil
import zipfile
from pathlib import Path

# Standard library only: the Windows release job runs this without the project's environment.
REPO = Path(__file__).resolve().parents[2]
DOCS = {  # destination name -> source in the repository
    "README.md": "docs/USER-GUIDE.md",
    "THIRD-PARTY.md": "docs/THIRD-PARTY.md",
    "LICENSE": "LICENSE",
    "MODEL_LICENSE.md": "MODEL_LICENSE.md",
}
JUNK = {".DS_Store", "__MACOSX", "Thumbs.db"}


def assemble(
    out: Path,
    external: Path,
    device_dir: Path,
    model: Path,
    markov: Path,
    rhythm: Path,
    patterns: Path,
    repo: Path = REPO,
) -> None:
    """Writes the package folder `out` (replacing it) from the built parts."""
    if not (model / "weights.bin").is_file():
        raise SystemExit(f"no exported model in {model}: run make export or download model-N")
    if external.suffix not in (".mxo", ".mxe64") or not external.exists():
        raise SystemExit(f"no external at {external}")
    if out.exists():
        shutil.rmtree(out)
    data = out / "sus-data"
    (data / "patterns").mkdir(parents=True)
    shutil.copy2(device_dir / "sus.amxd", out / "sus.amxd")
    scripts = sorted(device_dir.glob("sus_*.js"))  # written next to the device by ml.device.amxd
    if not scripts:
        raise SystemExit(f"no device scripts in {device_dir}")
    for script in scripts:
        shutil.copy2(script, out / script.name)
    if external.is_dir():  # the macOS bundle
        shutil.copytree(external, out / external.name, symlinks=True)
    else:
        shutil.copy2(external, out / external.name)
    shutil.copytree(model, data / "model")
    shutil.copy2(markov, data / "markov.json")
    shutil.copy2(rhythm, data / "rhythm_patterns.json")
    for p in sorted(patterns.glob("*.json")):
        shutil.copy2(p, data / "patterns" / p.name)
    for name, src in DOCS.items():
        shutil.copy2(repo / src, out / name)
    for p in list(out.rglob("*")):
        if p.name in JUNK:
            shutil.rmtree(p) if p.is_dir() else p.unlink()


def write_zip(folder: Path, zip_path: Path) -> None:
    """`folder` as a zip whose single top-level entry is the folder itself."""
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as z:
        for p in sorted(folder.rglob("*")):
            if p.is_file():
                z.write(p, Path(folder.name) / p.relative_to(folder))


def main(argv: list[str] | None = None) -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out", type=Path)
    ap.add_argument("--external", type=Path, required=True)
    ap.add_argument("--device-dir", type=Path, default=Path("engine-cpp/build-max/device"))
    ap.add_argument("--model", type=Path, default=Path("artifacts/export/model"))
    ap.add_argument("--markov", type=Path, default=Path("artifacts/export/markov.json"))
    ap.add_argument("--rhythm", type=Path, default=Path("artifacts/rhythm_patterns.json"))
    ap.add_argument("--patterns", type=Path, default=Path("presets/patterns"))
    ap.add_argument("--zip", type=Path)
    args = ap.parse_args(argv)
    assemble(
        args.out,
        args.external,
        args.device_dir,
        args.model,
        args.markov,
        args.rhythm,
        args.patterns,
    )
    if args.zip:
        write_zip(args.out, args.zip)
        print(f"wrote {args.zip}")
    print(f"wrote {args.out}")


if __name__ == "__main__":
    main()
