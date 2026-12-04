"""Uji: detektor C (sw/detector/detector.c) memberi event yang sama dengan Python.

Skenario sintetis dari detector_lib.build_scenario() ditulis ke CSV, dijalankan
lewat Python dan lewat `detector_test --replay`; keduanya harus identik.
Dijalankan oleh `make -C sw/game check`.
"""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import detector_lib as dl  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))


def main():
    exe = os.path.join(ROOT, "sw", "game", "detector_test" + (".exe" if os.name == "nt" else ""))
    rows, expected = dl.build_scenario()
    py = dl.run_rows(dl.JumpDetector(dl.Params(), dl.H_FRAME), rows)
    with tempfile.NamedTemporaryFile("w", suffix=".csv", delete=False) as f:
        for t, by, fy, bn, fn in rows:
            f.write(f"{t},{by!r},{fy!r},{bn},{fn}\n")
        path = f.name
    try:
        c = subprocess.run([exe, "--replay", path], capture_output=True, text=True, check=True).stdout.strip()
    finally:
        os.remove(path)
    ok = py == c == expected
    print(f"[{'PASS' if ok else 'FAIL'}] detektor C = Python = '{expected}' (Python '{py}', C '{c}')")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
