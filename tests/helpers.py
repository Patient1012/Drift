"""Shared helpers for the Drift end-to-end test suite."""

import os
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

BINARY = None
IS_WINDOWS = os.name == "nt"


def tool(*arguments, cwd=None, env=None, timeout=60):
    command = [str(BINARY)] + [str(argument) for argument in arguments]
    run_env = os.environ.copy()
    if env:
        run_env.update(env)
    return subprocess.run(
        command,
        cwd=str(cwd) if cwd else None,
        env=run_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=timeout,
    )


def write(path, text):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def program_exit(code):
    return "i32 main() {\n    return %d;\n}\n" % code


def program_with_float():
    return (
        "i32 main() {\n"
        "    f32 small = 1.5f;\n"
        "    f64 value = 1.5;\n"
        "    if (small > 1.0f) {\n"
        "        if (value > 1.0) {\n"
        "            return 3;\n"
        "        }\n"
        "    }\n"
        "    return 4;\n"
        "}\n"
    )


def program_with_f32_semantics():
    return (
        "f32 half(f32 x) {\n"
        "    return x / 2.0f;\n"
        "}\n"
        "i32 main() {\n"
        "    f32 rounded = 16777217.0f;\n"
        "    if (rounded != 16777216.0f) { return 1; }\n"
        "    if (half(9.0f) != 4.5f) { return 2; }\n"
        "    f64 wide = 16777217.0;\n"
        "    f32 narrow = 16777217.0f;\n"
        "    if (wide == narrow) { return 3; }\n"
        "    f32 nan = 0.0f / 0.0f;\n"
        "    if (nan == nan) { return 4; }\n"
        "    if (nan != nan) { return 42; }\n"
        "    return 5;\n"
        "}\n"
    )


def executable_name(directory, stem):
    suffix = ".exe" if IS_WINDOWS else ""
    return Path(directory) / (stem + suffix)
