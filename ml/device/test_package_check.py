"""The package checker finds what a broken package lacks or must not ship."""

from __future__ import annotations

import struct
from pathlib import Path

import pytest

from ml.device.package_check import MACOS, REQUIRED, WINDOWS, pe_exports, problems


def fake_dll(machine: int = 0x8664, exports: tuple[str, ...] = ("ext_main",)) -> bytes:
    """A minimal 64-bit PE image: headers, one section holding an export table."""
    pe, opt_size, sec_rva, sec_raw = 0x40, 240, 0x1000, 0x200
    names = b"".join(n.encode() + b"\0" for n in exports)
    # Export directory (40 bytes), then the name pointer table, then the names.
    ptrs = sec_rva + 40
    name_at = ptrs + 4 * len(exports)
    table = bytearray(40)
    struct.pack_into("<I", table, 24, len(exports))
    struct.pack_into("<I", table, 32, ptrs)
    offs, at = [], name_at
    for n in exports:
        offs.append(at)
        at += len(n) + 1
    body = bytes(table) + b"".join(struct.pack("<I", o) for o in offs) + names
    img = bytearray(sec_raw + len(body))
    img[:2] = b"MZ"
    struct.pack_into("<I", img, 0x3C, pe)
    img[pe : pe + 4] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", img, pe + 4, machine, 1, 0, 0, 0, opt_size, 0)
    opt = pe + 24
    struct.pack_into("<H", img, opt, 0x20B)
    struct.pack_into("<II", img, opt + 112, sec_rva if exports else 0, len(body))
    sec = opt + opt_size
    struct.pack_into("<IIII", img, sec + 8, len(body), sec_rva, len(body), sec_raw)
    img[sec_raw:] = body
    return bytes(img)


def make(root: Path, platform: str = "macos") -> None:
    for rel in REQUIRED + (MACOS if platform == "macos" else WINDOWS):
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("{}")
    (root / "sus.amxd").write_text("sus_strip.js sus_keys.js sus_clip.js sus~")
    (root / "sus-data/patterns").mkdir(parents=True)
    (root / "sus-data/patterns/sustain.json").write_text("{}")
    if platform == "windows":
        (root / "sus~.mxe64").write_bytes(fake_dll())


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


def test_a_windows_package_passes_and_its_dll_is_checked(tmp_path: Path) -> None:
    make(tmp_path, "windows")
    assert problems(tmp_path) == []
    dll = tmp_path / "sus~.mxe64"
    dll.write_bytes(fake_dll(exports=("main", "other")))
    assert problems(tmp_path) == ["the external does not export ext_main"]
    dll.write_bytes(fake_dll(machine=0xAA64))  # an ARM64 build
    assert problems(tmp_path) == ["the external is not x64 (machine 0xaa64)"]
    dll.write_bytes(b"{}")
    assert problems(tmp_path)[0].startswith("the external is not a valid Windows DLL")


def test_a_package_without_any_external_is_reported(tmp_path: Path) -> None:
    make(tmp_path)
    for rel in MACOS:
        (tmp_path / rel).unlink()
    (tmp_path / "sus~.mxo/Contents/MacOS").rmdir()
    (tmp_path / "sus~.mxo/Contents").rmdir()
    (tmp_path / "sus~.mxo").rmdir()
    assert "missing the external (sus~.mxo or sus~.mxe64)" in problems(tmp_path)


def test_pe_exports_reads_the_names() -> None:
    assert pe_exports(fake_dll(exports=("ext_main", "b"))) == (0x8664, ["ext_main", "b"])
    assert pe_exports(fake_dll(exports=())) == (0x8664, [])
    with pytest.raises(ValueError, match="MZ"):
        pe_exports(b"\x7fELF" + bytes(100))


def test_a_broken_macos_bundle_is_reported(tmp_path: Path) -> None:
    make(tmp_path)
    (tmp_path / "sus~.mxo/Contents/Info.plist").unlink()
    assert "missing sus~.mxo/Contents/Info.plist" in problems(tmp_path)
