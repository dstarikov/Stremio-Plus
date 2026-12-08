#!/usr/bin/env python3
"""Exercise skip-segment chapter classification and lookup with ASan and UBSan."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
sdl = shlex.split(subprocess.check_output(["pkg-config", "--cflags", "sdl2"], text=True))
with tempfile.TemporaryDirectory(prefix="stremio-skip-segments-") as temporary:
    binary = Path(temporary) / "skip_segments"
    subprocess.run([os.environ.get("HOST_CXX", "clang++-18"), "-std=c++20", "-O1", "-g",
        "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        "-I" + str(root / "src"), *sdl,
        str(root / "src/skip_segments.cpp"), str(root / "tests/test_skip_segments.cpp"),
        "-o", str(binary)], check=True, timeout=90)
    run = subprocess.run([str(binary)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"), timeout=30)
    print(run.stdout, end="")
    run.check_returncode()
