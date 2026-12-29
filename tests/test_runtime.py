"""End-to-end tests for Drift stdlib interfaces and the opt-in C runtime."""

import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

import helpers
from helpers import executable_name, program_exit, tool, write


class RuntimeTests(unittest.TestCase):
    """End-to-end tests for stdlib interfaces and the opt-in C runtime."""

    @classmethod
    def setUpClass(cls):
        if helpers.BINARY is None or not Path(helpers.BINARY).exists():
            raise unittest.SkipTest("drift binary not found: %s" % helpers.BINARY)
        compiler_root = Path(helpers.BINARY).resolve().parent
        cls.compiler_std = compiler_root / "std"
        cls.compiler_runtime = compiler_root / "runtime"

    def setUp(self):
        self.directory = Path(tempfile.mkdtemp(prefix="drift-runtime-"))

    def tearDown(self):
        shutil.rmtree(self.directory, ignore_errors=True)

    def _build(self, source, *extra, env=None, name="main.drf"):
        path = self.directory / name
        write(path, source)
        result = tool("build", path, "-b", self.directory / "build",
                      *extra, cwd=self.directory, env=env)
        return result

    def _run(self, source, env=None, name="main.drf"):
        path = self.directory / name
        write(path, source)
        return tool("run", path, cwd=self.directory, env=env)

    @unittest.skipUnless(sys.platform.startswith("linux"),
                         "runtime execution verified on Linux")
    def test_std_io_hello_world(self):
        source = (
            'import("std.io");\n'
            '\n'
            'void main() {\n'
            '    io.println("Hello, world!");\n'
            '    io.print("Enter something: ");\n'
            '}\n'
        )
        result = self._run(source)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "Hello, world!\nEnter something: ")

    @unittest.skipUnless(sys.platform.startswith("linux"),
                         "runtime execution verified on Linux")
    def test_std_io_multiple_calls_empty_and_punctuation(self):
        source = (
            'import("std.io");\n'
            '\n'
            'void say(str message) {\n'
            '    io.print(message);\n'
            '}\n'
            '\n'
            'void main() {\n'
            '    io.println("");\n'
            '    io.println("Spaces, punctuation! 100% %s \\"hi\\"");\n'
            '    say("no newline");\n'
            '    io.println("!");\n'
            '    io.print("");\n'
            '}\n'
        )
        result = self._run(source)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            result.stdout,
            '\nSpaces, punctuation! 100% %s "hi"\nno newline!\n',
        )

    @unittest.skipUnless(sys.platform.startswith("linux"),
                         "runtime execution verified on Linux")
    def test_std_io_calls_inside_control_flow(self):
        source = (
            'import("std.io");\n'
            '\n'
            'void main() {\n'
            '    for (i32 i = 0; i < 3; i = i + 1) {\n'
            '        if (i == 1) {\n'
            '            io.println("one");\n'
            '        }\n'
            '        else {\n'
            '            io.print(".");\n'
            '        }\n'
            '    }\n'
            '    io.println("");\n'
            '}\n'
        )
        result = self._run(source)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, ".one\n.\n")

    @unittest.skipUnless(sys.platform.startswith("linux"),
                         "runtime execution verified on Linux")
    def test_no_import_program_builds_without_runtime(self):
        empty_runtime = self.directory / "empty-runtime"
        empty_runtime.mkdir()
        result = self._build(program_exit(21),
                             env={"DRIFT_RUNTIME_DIR": str(empty_runtime)})
        self.assertEqual(result.returncode, 0, result.stderr)
        executable = executable_name(self.directory / "build", "main")
        self.assertEqual(subprocess.run([str(executable)], timeout=30).returncode,
                         21)
        self.assertFalse((self.directory / "build" / "runtime").exists())

    def test_missing_runtime_component_is_reported(self):
        empty_runtime = self.directory / "empty-runtime"
        empty_runtime.mkdir()
        source = 'import("std.io");\nvoid main() { io.println("hi"); }\n'
        result = self._build(source,
                             env={"DRIFT_RUNTIME_DIR": str(empty_runtime)})
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("runtime component 'io' is missing source", result.stderr)
        self.assertIn("io/io.c", result.stderr)

    def test_unimplemented_stdlib_interface_is_reported(self):
        custom_std = self.directory / "custom-std"
        write(custom_std / "future.drf", "void future.write(str text);\n")
        source = (
            'import("std.future");\n'
            'void main() {\n'
            '    future.write("hello");\n'
            '}\n'
        )
        result = self._build(source,
                             env={"DRIFT_STDLIB_DIR": str(custom_std)})
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("runtime component 'future' has no implementation",
                      result.stderr)
        self.assertIn("future_write", result.stderr)

    def test_void_parameter_in_interface_is_rejected(self):
        custom_std = self.directory / "bad-std"
        write(custom_std / "bad.drf", "void bad.func(void x);\n")
        source = 'import("std.bad");\nvoid main() { }\n'
        result = self._build(source, env={"DRIFT_STDLIB_DIR": str(custom_std)})
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("parameter cannot have type 'void'", result.stderr)

    def test_unsupported_target_os_runtime_is_reported(self):
        source = 'import("std.io");\nvoid main() { io.println("hi"); }\n'
        for target in ("macos", "windows"):
            result = self._build(source, "--target-os", target)
            self.assertNotEqual(result.returncode, 0, target)
            self.assertIn("runtime component 'io' is not implemented",
                          result.stderr)
            self.assertIn(target, result.stderr)

    def test_cross_target_assembly_uses_mangled_runtime_symbols(self):
        source = 'import("std.io");\nvoid main() { io.println("hi"); io.print("x"); }\n'
        path = self.directory / "std_io.drf"
        write(path, source)
        cases = {
            ("linux", "x86_64"): ("io_println", "io_print"),
            ("linux", "arm64"): ("io_println", "io_print"),
            ("macos", "x86_64"): ("_io_println", "_io_print"),
            ("macos", "arm64"): ("_io_println", "_io_print"),
            ("windows", "x86_64"): ("io_println", "io_print"),
            ("windows", "arm64"): ("io_println", "io_print"),
        }
        clang = shutil.which("clang")
        for (target_os, target_arch), (println_symbol, print_symbol) in cases.items():
            assembly = self.directory / ("%s-%s.s" % (target_os, target_arch))
            result = tool("emit-asm", path, "-o", assembly,
                          "--target-os", target_os,
                          "--target-arch", target_arch,
                          cwd=self.directory)
            self.assertEqual(result.returncode, 0,
                             "%s/%s: %s" % (target_os, target_arch, result.stderr))
            lines = [" ".join(line.split())
                     for line in assembly.read_text(encoding="utf-8").splitlines()]
            instruction = "bl" if target_arch == "arm64" else "call"
            self.assertIn("%s %s" % (instruction, println_symbol), lines,
                          "%s/%s" % (target_os, target_arch))
            self.assertIn("%s %s" % (instruction, print_symbol), lines,
                          "%s/%s" % (target_os, target_arch))
            if clang and sys.platform.startswith("linux"):
                triple = {
                    ("linux", "x86_64"): "x86_64-linux-gnu",
                    ("linux", "arm64"): "aarch64-linux-gnu",
                    ("macos", "x86_64"): "x86_64-apple-macos",
                    ("macos", "arm64"): "arm64-apple-macos",
                    ("windows", "x86_64"): "x86_64-pc-windows-msvc",
                    ("windows", "arm64"): "aarch64-pc-windows-msvc",
                }[(target_os, target_arch)]
                obj = self.directory / ("%s-%s.o" % (target_os, target_arch))
                assembled = subprocess.run(
                    [clang, "--target=" + triple, "-c", str(assembly),
                     "-o", str(obj)],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                    timeout=60,
                )
                self.assertEqual(assembled.returncode, 0,
                                 "%s: %s" % (triple, assembled.stderr))

    @unittest.skipIf(helpers.IS_WINDOWS, "POSIX shell wrappers")
    def test_runtime_objects_are_passed_to_linker_and_failures_reported(self):
        if not (shutil.which("cc") or shutil.which("clang")):
            self.skipTest("a C compiler driver is not installed")
        log = self.directory / "linker.log"
        real_cc = shutil.which("cc") or shutil.which("clang")
        mock_linker = self.directory / "mock_linker"
        write(mock_linker,
              '#!/bin/sh\n'
              'printf "LINK %%s\\n" "$*" >> "%s"\n'
              'exec "%s" "$@"\n' % (log, real_cc))
        mock_linker.chmod(mock_linker.stat().st_mode | stat.S_IXUSR)
        source = 'import("std.io");\nvoid main() { io.println("hi"); }\n'
        result = self._build(source, "--linker", str(mock_linker))
        self.assertEqual(result.returncode, 0, result.stderr)
        line = log.read_text(encoding="utf-8").strip()
        parts = line.split()
        self.assertGreaterEqual(len(parts), 3)
        self.assertTrue(any(part.endswith("main.o") for part in parts), line)
        self.assertTrue(any("runtime" in part and part.endswith(".o")
                            for part in parts), line)
        self.assertTrue(any(part.endswith("io_io_c.o") for part in parts), line)

        bad_linker = self.directory / "bad_linker"
        write(bad_linker,
              '#!/bin/sh\necho "mock link failure" >&2\nexit 5\n')
        bad_linker.chmod(bad_linker.stat().st_mode | stat.S_IXUSR)
        failure = self._build(source, "--linker", str(bad_linker))
        self.assertNotEqual(failure.returncode, 0)
        self.assertIn("linker failed", failure.stderr)
        self.assertIn("exit code 5", failure.stderr)
        self.assertIn("mock link failure", failure.stderr)

    @unittest.skipUnless(sys.platform.startswith("linux"),
                         "runtime execution verified on Linux")
    def test_stdlib_and_runtime_directory_overrides(self):
        custom_std = self.directory / "custom-std"
        custom_runtime = self.directory / "custom-runtime"
        shutil.copytree(self.compiler_std, custom_std)
        shutil.copytree(self.compiler_runtime, custom_runtime)
        source = 'import("std.io");\nvoid main() { io.println("overrides"); }\n'
        env = {
            "DRIFT_STDLIB_DIR": str(custom_std),
            "DRIFT_RUNTIME_DIR": str(custom_runtime),
        }
        result = self._build(source, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        executable = executable_name(self.directory / "build", "main")
        executed = subprocess.run([str(executable)], stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, timeout=30)
        self.assertEqual(executed.returncode, 0, executed.stderr)
        self.assertEqual(executed.stdout, "overrides\n")
        self.assertTrue((self.directory / "build" / "runtime").exists())

    @unittest.skipUnless(sys.platform.startswith("linux"),
                         "runtime execution verified on Linux")
    def test_runtime_object_cache_rebuilds_on_source_change(self):
        custom_runtime = self.directory / "custom-runtime"
        shutil.copytree(self.compiler_runtime, custom_runtime)
        source = 'import("std.io");\nvoid main() { io.println("cached"); }\n'
        env = {"DRIFT_RUNTIME_DIR": str(custom_runtime)}
        build = self.directory / "build"

        self.assertEqual(self._build(source, env=env).returncode, 0)
        cache = build / "runtime" / "x86_64-linux-gnu"
        objects = sorted(cache.glob("*.o"))
        self.assertEqual(len(objects), 2)
        first_mtimes = {p.name: p.stat().st_mtime_ns for p in objects}

        self.assertEqual(self._build(source, env=env).returncode, 0)
        self.assertEqual(
            {p.name: p.stat().st_mtime_ns for p in objects}, first_mtimes,
            "unchanged runtime sources should reuse cached objects",
        )

        header = custom_runtime / "os" / "os.h"
        future = time.time() + 10
        os.utime(header, (future, future))
        self.assertEqual(self._build(source, env=env).returncode, 0)
        self.assertNotEqual(
            {p.name: p.stat().st_mtime_ns for p in objects}, first_mtimes,
            "touching a runtime header should rebuild cached objects",
        )
