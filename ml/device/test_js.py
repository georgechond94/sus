"""Runs the Node tests of the device's Max scripts (ml/device/js), when Node is installed."""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

JS = Path(__file__).parent / "js"


@pytest.mark.skipif(shutil.which("node") is None, reason="Node is not installed")
def test_max_scripts_pass_their_node_tests() -> None:
    result = subprocess.run(
        ["node", "--test", str(JS / "test_device_js.mjs")],
        capture_output=True,
        text=True,
        check=False,
    )
    assert result.returncode == 0, result.stdout + result.stderr
