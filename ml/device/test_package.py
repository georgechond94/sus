"""The packager lays out the same device folder for macOS and Windows."""

from __future__ import annotations

import sys
import zipfile
from pathlib import Path

import pytest

from ml.device.amxd import SCRIPTS
from ml.device.package import assemble, write_zip
from ml.device.package_check import problems
from ml.device.test_package_check import fake_dll


def parts(root: Path, platform: str) -> dict[str, Path]:
    dev = root / "device"
    dev.mkdir(parents=True)
    (dev / "sus.amxd").write_text("sus_strip.js sus_keys.js sus_clip.js sus~")
    for s in SCRIPTS:
        (dev / s).write_text("// js")
    model = root / "model"
    model.mkdir()
    for name in ("weights.bin", "vocab.json", "model_card.json"):
        (model / name).write_text("{}")
    (model / ".DS_Store").write_text("")  # Finder debris must not ship
    pats = root / "patterns"
    pats.mkdir()
    (pats / "sustain.json").write_text("{}")
    (root / "markov.json").write_text("{}")
    (root / "rhythm.json").write_text("{}")
    if platform == "windows":
        external = root / "build/sus~.mxe64"
        external.parent.mkdir()
        external.write_bytes(fake_dll())
    else:
        external = root / "build/sus~.mxo"
        (external / "Contents/MacOS").mkdir(parents=True)
        (external / "Contents/MacOS/sus~").write_text("")
        (external / "Contents/Info.plist").write_text("")
    return {
        "external": external,
        "device_dir": dev,
        "model": model,
        "markov": root / "markov.json",
        "rhythm": root / "rhythm.json",
        "patterns": pats,
    }


@pytest.mark.parametrize("platform", ["macos", "windows"])
def test_the_package_has_everything_the_checker_wants(tmp_path: Path, platform: str) -> None:
    out = tmp_path / "dist/sus"
    assemble(out, **parts(tmp_path / "parts", platform))
    found = [p for p in problems(out) if "slice" not in p and "signature" not in p]
    assert found == []
    assert not (out / "sus-data/model/.DS_Store").exists()
    assert (out / "sus-data/patterns/sustain.json").is_file()


def test_the_zip_holds_one_sus_folder(tmp_path: Path) -> None:
    out = tmp_path / "dist/sus"
    assemble(out, **parts(tmp_path / "parts", "windows"))
    zip_path = tmp_path / "dist/sus-1.0-windows.zip"
    write_zip(out, zip_path)
    with zipfile.ZipFile(zip_path) as z:
        names = z.namelist()
    assert {n.split("/")[0] for n in names} == {"sus"}
    assert "sus/sus~.mxe64" in names
    assert "sus/sus-data/model/weights.bin" in names


def test_the_package_needs_no_third_party_python() -> None:
    # The Windows release job runs the packager and checker with a bare Python.
    import ast

    for name in ("package.py", "package_check.py"):
        tree = ast.parse((Path(__file__).parent / name).read_text())
        mods = {
            (n.module or "") if isinstance(n, ast.ImportFrom) else a.name
            for n in ast.walk(tree)
            if isinstance(n, ast.Import | ast.ImportFrom)
            for a in n.names
        }
        assert all(m.split(".")[0] in sys.stdlib_module_names | {"__future__"} for m in mods), mods


def test_no_model_stops_the_package(tmp_path: Path) -> None:
    p = parts(tmp_path / "parts", "windows")
    (p["model"] / "weights.bin").unlink()
    with pytest.raises(SystemExit, match="no exported model"):
        assemble(tmp_path / "out", **p)
