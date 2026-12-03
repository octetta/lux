#!/usr/bin/env python3
"""Unit tests for tools/luxgen.py (.lux DSL parser, layout engine, and --strict checks)."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LUXGEN = ROOT / "tools" / "luxgen.py"


def run_luxgen(src: str, *args: str) -> subprocess.CompletedProcess:
    with tempfile.NamedTemporaryFile("w", suffix=".lux", delete=False) as tf:
        tf.write(src)
        path = tf.name
    try:
        return subprocess.run(
            [sys.executable, str(LUXGEN), path, *args],
            capture_output=True,
            text=True,
        )
    finally:
        Path(path).unlink(missing_ok=True)


def test_row_col_flex_pct_align():
    src = """
    canvas 200x100
    col ID_ROOT (200x100, pad: 10, gap: 10) {
        row (h: 20, gap: 10) {
            panel ID_A (w: 25%, dirty)
            panel ID_B (flex: 1, dirty)
        }
        panel ID_C (w: 60, h: 40, align: center, dirty)
    }
    """
    # Note: col inner box = 180x80. row takes h=20 -> ID_A w=45 (25% of 180), ID_B w=180-45-10=125.
    # ID_C sits at y=10+20+10=40, w=60, h=40.
    res = run_luxgen(src, "--json", "--strict")
    assert res.returncode == 0, res.stderr
    regs = {r["id"]: r for r in json.loads(res.stdout)}
    assert regs["ID_A"]["x"] == 10 and regs["ID_A"]["w"] == 45 and regs["ID_A"]["h"] == 20
    assert regs["ID_B"]["x"] == 65 and regs["ID_B"]["w"] == 125
    assert regs["ID_C"]["y"] == 40 and regs["ID_C"]["w"] == 60 and regs["ID_C"]["h"] == 40


def test_grid_stack_and_transparent_layers():
    src = """
    canvas 100x100
    grid ID_GRID (cols: 2, rows: 2, pad: 10, gap: [10, 10], dirty) {
        repeat 4 as i {
            btn ID_G{i1} (sensitive, dirty, tag_a: {i})
        }
    }
    stack ID_HUD (100x100) {
        zone ID_HOT (x: 10, y: 10, w: 20, h: 20, sensitive)
        panel ID_SHIELD (opaque)
    }
    """
    res = run_luxgen(src, "--json", "--strict")
    assert res.returncode == 0, res.stderr
    regs = {r["id"]: r for r in json.loads(res.stdout)}
    # Grid inner = 80x80, 2x2 with 10px gap -> 35x35 cells
    assert (regs["ID_G1"]["x"], regs["ID_G1"]["y"], regs["ID_G1"]["w"], regs["ID_G1"]["h"]) == (10, 10, 35, 35)
    assert (regs["ID_G4"]["x"], regs["ID_G4"]["y"], regs["ID_G4"]["w"], regs["ID_G4"]["h"]) == (55, 55, 35, 35)
    # Transparent stack + hotspot (no dirty, no opaque) + opaque shield (no dirty)
    assert regs["ID_HUD"]["flags"] == []
    assert regs["ID_HOT"]["flags"] == ["sensitive"]
    assert regs["ID_SHIELD"]["flags"] == ["opaque"]


def test_msg_and_strict_validation():
    src_ok = """
    canvas 100x50
    panel ID_BG (100x50, dirty) {
        slider ID_S1 (h: 20, sensitive, dirty, msg: MSG_SLIDE)
    }
    """
    res = run_luxgen(src_ok, "--strict")
    assert res.returncode == 0, res.stderr
    assert "MSG_NONE = 0" in res.stdout and "MSG_SLIDE" in res.stdout
    assert "REGION_MSGS[REGION_COUNT]" in res.stdout

    # Out-of-bounds fails under --strict
    res_oob = run_luxgen("canvas 100x50\npanel ID_BIG (120x50, dirty)", "--strict")
    assert res_oob.returncode != 0

    # Duplicate ID fails
    res_dup = run_luxgen("canvas 100x50\npanel ID_X (10x10)\npanel ID_X (10x10)")
    assert res_dup.returncode != 0

    # Zero-size sensitive fails
    res_zero = run_luxgen("canvas 100x50\nbtn ID_Z (w: 0, h: 10, sensitive)")
    assert res_zero.returncode != 0


def test_scale():
    src = """
    canvas 80x24
    panel ID_TOP (80x1, opaque) {
        btn ID_BTN (x: 14, y: 0, w: 7, h: 1, sensitive)
    }
    """
    res = run_luxgen(src, "--scale", "8x15", "--json", "--strict")
    assert res.returncode == 0, res.stderr
    regs = {r["id"]: r for r in json.loads(res.stdout)}
    assert (regs["ID_TOP"]["w"], regs["ID_TOP"]["h"]) == (640, 15)
    assert (regs["ID_BTN"]["x"], regs["ID_BTN"]["y"], regs["ID_BTN"]["w"], regs["ID_BTN"]["h"]) == (112, 0, 56, 15)


def test_labels_and_colors():
    src = """
    canvas 200x60
    col ID_BG (200x60, dirty) {
        label ID_TITLE (h: 16, dirty, text: "HELLO LUX", fg: 11, bg: 8)
        sep ID_DIV (h: 2, dirty, fg: 5)
        bitmap ID_ICON (w: 8, h: 8, dirty, fg: 10, bits: "FF818181818181FF")
    }
    """
    res = run_luxgen(src, "--strict")
    assert res.returncode == 0, res.stderr
    assert 'REGION_TEXTS[REGION_COUNT]' in res.stdout and '"HELLO LUX"' in res.stdout
    assert 'REGION_FG[REGION_COUNT]' in res.stdout and 'REGION_BG[REGION_COUNT]' in res.stdout
    assert 'REGION_BITS[REGION_COUNT]' in res.stdout and '"FF818181818181FF"' in res.stdout


def test_repo_examples():
    checks = [
        (ROOT / "examples" / "hello_meter" / "hello_meter.lux", 6, []),
        (ROOT / "examples" / "sid_console" / "sid_console.lux", 80, []),
        (ROOT / "examples" / "sid_tui" / "sid_tui.lux", 68, []),
        (ROOT / "examples" / "sid_tui" / "sid_tui.lux", 68, ["--scale", "8x15"]),
    ]
    for path, expected_count, extra in checks:
        res = subprocess.run(
            [sys.executable, str(LUXGEN), str(path), "--json", "--strict", *extra],
            capture_output=True, text=True,
        )
        assert res.returncode == 0, f"{path.name} failed: {res.stderr}"
        regs = json.loads(res.stdout)
        assert len(regs) == expected_count, f"{path.name}: expected {expected_count}, got {len(regs)}"


if __name__ == "__main__":
    test_row_col_flex_pct_align()
    test_grid_stack_and_transparent_layers()
    test_msg_and_strict_validation()
    test_scale()
    test_labels_and_colors()
    test_repo_examples()
    print("test_luxgen passed (row/col/flex/% + grid/stack/layers + msg + --scale + --strict + repo examples)")
