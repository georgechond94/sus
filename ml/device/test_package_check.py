"""The package checker finds what a broken package lacks or must not ship."""

from __future__ import annotations

from pathlib import Path

from ml.device.package_check import REQUIRED, problems


def make(root: Path) -> None:
    for rel in REQUIRED:
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("{}")
    (root / "sus.amxd").write_text("sus_strip.js sus_keys.js sus_clip.js sus~")
    (root / "sus-data/patterns").mkdir(parents=True)
    (root / "sus-data/patterns/sustain.json").write_text("{}")


def without_binary_checks(found: list[str]) -> list[str]:
    # The fake binary is not a Mach-O file, so lipo and codesign complain: not checked here.
    return [p for p in found if "slice" not in p and "signature" not in p]


def test_a_complete_package_passes(tmp_path: Path) -> None:
    make(tmp_path)
    assert without_binary_checks(problems(tmp_path)) == []


def test_a_missing_model_is_reported(tmp_path: Path) -> None:
    make(tmp_path)
    (tmp_path / "sus-data/model/weights.bin").unlink()
    assert "missing sus-data/model/weights.bin" in problems(tmp_path)


def test_user_files_must_not_ship(tmp_path: Path) -> None:
    make(tmp_path)
    (tmp_path / "sus-data/ratings.jsonl").write_text("")
    (tmp_path / "sus-data/ratings-20261214-1.jsonl").write_text("")
    (tmp_path / ".DS_Store").write_text("")
    found = problems(tmp_path)
    assert "must not ship sus-data/ratings.jsonl" in found
    assert "must not ship sus-data/ratings-20261214-1.jsonl" in found
    assert "must not ship .DS_Store" in found


def test_no_patterns_and_a_script_the_device_does_not_name(tmp_path: Path) -> None:
    make(tmp_path)
    (tmp_path / "sus-data/patterns/sustain.json").unlink()
    (tmp_path / "sus.amxd").write_text("sus_strip.js sus_keys.js sus~")
    found = problems(tmp_path)
    assert "no rhythm patterns in sus-data/patterns" in found
    assert "the device does not use sus_clip.js" in found
