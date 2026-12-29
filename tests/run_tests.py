#!/usr/bin/env python3
"""End-to-end tests for the Drift compiler and toolchain.

The tests drive the real CLI. Platform-specific tools are exercised when they
are available; mock assembler/linker wrappers verify command invocation and
error propagation without replacing the real toolchain.
"""

import argparse
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import unittest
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


class DriftTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if BINARY is None or not Path(BINARY).exists():
            raise unittest.SkipTest("drift binary not found: %s" % BINARY)

    def setUp(self):
        self.directory = Path(tempfile.mkdtemp(prefix="drift-tests-"))

    def tearDown(self):
        shutil.rmtree(self.directory, ignore_errors=True)

    # ------------------------------------------------------------------
    # CLI basics
    # ------------------------------------------------------------------

    def test_version(self):
        result = tool("--version")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("drift", result.stdout.lower())
        self.assertRegex(result.stdout, r"\d+\.\d+\.\d+")

    def test_help_lists_commands(self):
        result = tool("--help")
        self.assertEqual(result.returncode, 0, result.stderr)
        for command in ("build", "compile", "run", "emit-asm", "clean", "doctor"):
            self.assertIn(command, result.stdout)

    def test_unknown_option_fails(self):
        result = tool("build", "missing.drf", "--not-an-option")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unknown option", result.stderr)

    def test_missing_input_fails(self):
        result = tool("build")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("requires a source file", result.stderr)

    # ------------------------------------------------------------------
    # Assembly generation
    # ------------------------------------------------------------------

    def test_compile_legacy_stdout(self):
        # Legacy compile defaults to the host platform; on macOS (arm64) that
        # produces ARM assembly. Force x86_64/linux to match the expected
        # .intel_syntax noprefix output.
        source = self.directory / "main.drf"
        write(source, program_exit(42))
        result = tool("compile", source, "--target-arch", "x86_64", "--target-os", "linux")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(".intel_syntax noprefix", result.stdout)
        self.assertIn("main:", result.stdout)
        self.assertIn(".globl", result.stdout)

    def test_emit_asm_writes_build_directory(self):
        source = self.directory / "main.drf"
        write(source, program_exit(42))
        result = tool("emit-asm", source, "-b", self.directory / "out")
        self.assertEqual(result.returncode, 0, result.stderr)
        assembly = self.directory / "out" / "main.s"
        self.assertTrue(assembly.exists())
        self.assertIn("Wrote", result.stdout)

    def test_target_specific_assembly(self):
        source = self.directory / "float.drf"
        write(source, program_with_float())

        cases = {
            ("linux", "x86_64"): ["main:", ".note.GNU-stack", ".rodata", ".type"],
            ("macos", "x86_64"): ["_main:", "__TEXT,__const"],
            ("windows", "x86_64"): ["main:", ".rdata"],
            ("macos", "arm64"): ["_main:"],
            ("windows", "arm64"): ["main:"],
            ("linux", "arm64"): ["main:", ".note.GNU-stack"],
        }
        for (target_os, target_arch), expected in cases.items():
            output = self.directory / ("%s-%s.s" % (target_os, target_arch))
            result = tool(
                "emit-asm",
                source,
                "-o",
                output,
                "--target-os",
                target_os,
                "--target-arch",
                target_arch,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            text = output.read_text(encoding="utf-8")
            for fragment in expected:
                self.assertIn(fragment, text,
                              "%s/%s missing %s" % (target_os, target_arch, fragment))
            if target_os != "linux":
                self.assertNotIn(".note.GNU-stack", text)
                self.assertNotIn(".type ", text)

    def test_cross_assembly_with_clang(self):
        if sys.platform.startswith("linux") is False:
            self.skipTest("cross-assembly check runs on the Linux CI job")
        clang = shutil.which("clang")
        if not clang:
            self.skipTest("clang is not installed")
        source = self.directory / "float.drf"
        write(source, program_with_float())

        targets = {
            ("linux", "x86_64"): "x86_64-linux-gnu",
            ("linux", "arm64"): "aarch64-linux-gnu",
            ("macos", "x86_64"): "x86_64-apple-macos",
            ("macos", "arm64"): "arm64-apple-macos",
            ("windows", "x86_64"): "x86_64-pc-windows-msvc",
            ("windows", "arm64"): "aarch64-pc-windows-msvc",
        }
        for (target_os, target_arch), triple in targets.items():
            assembly = self.directory / ("%s-%s.s" % (target_os, target_arch))
            result = tool(
                "emit-asm",
                source,
                "-o",
                assembly,
                "--target-os",
                target_os,
                "--target-arch",
                target_arch,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            assembled = self.directory / ("%s-%s.o" % (target_os, target_arch))
            result = subprocess.run(
                [clang, "--target=" + triple, "-c", str(assembly),
                 "-o", str(assembled)],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=60,
            )
            self.assertEqual(result.returncode, 0,
                             "%s: %s" % (triple, result.stderr))
            self.assertTrue(assembled.exists())

    # ------------------------------------------------------------------
    # Build, link, execute
    # ------------------------------------------------------------------

    def test_build_and_execute(self):
        source = self.directory / "main.drf"
        write(source, program_exit(42))
        result = tool("build", source, "-b", self.directory / "build")
        self.assertEqual(result.returncode, 0, result.stderr)
        executable = executable_name(self.directory / "build", "main")
        self.assertTrue(executable.exists())
        self.assertIn("Built", result.stdout)
        execution = subprocess.run([str(executable)], timeout=30)
        self.assertEqual(execution.returncode, 42)

    def test_build_keeps_intermediates(self):
        source = self.directory / "main.drf"
        write(source, program_exit(2))
        build = self.directory / "build"
        result = tool("build", source, "-b", build)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue((build / "main.s").exists())
        self.assertTrue((build / "main.o").exists() or
                        (build / "main.obj").exists())

    def test_build_removes_intermediates_when_requested(self):
        source = self.directory / "main.drf"
        write(source, program_exit(2))
        build = self.directory / "build"
        result = tool("build", source, "-b", build,
                      "--no-keep-intermediates")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse((build / "main.s").exists())
        self.assertFalse((build / "main.o").exists())
        self.assertFalse((build / "main.obj").exists())

    def test_paths_with_spaces(self):
        source = self.directory / "source with spaces" / "my program.drf"
        write(source, program_exit(9))
        build = self.directory / "build dir"
        output = build / "my program"
        result = tool("build", source, "-b", build, "-o", output)
        self.assertEqual(result.returncode, 0, result.stderr)
        actual = Path(str(output) + (".exe" if IS_WINDOWS else ""))
        self.assertTrue(actual.exists())
        self.assertEqual(subprocess.run([str(actual)], timeout=30).returncode, 9)

    def test_run_propagates_exit_code_and_cleans_up(self):
        source = self.directory / "main.drf"
        write(source, program_exit(7))
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 7, result.stderr)
        self.assertFalse((self.directory / "build").exists())

    def test_run_accepts_program_arguments_after_separator(self):
        source = self.directory / "main.drf"
        write(source, program_exit(5))
        result = tool("run", source, "--", "one", "two", cwd=self.directory)
        self.assertEqual(result.returncode, 5, result.stderr)

    def test_compiler_error_has_source_location(self):
        source = self.directory / "bad.drf"
        write(source, "i32 main() {\n    return missing;\n}\n")
        result = tool("build", source)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("bad.drf:2:", result.stderr)
        self.assertIn("undefined variable 'missing'", result.stderr)

    # ------------------------------------------------------------------
    # f32 / binary32
    # ------------------------------------------------------------------

    def test_f32_binary32_semantics(self):
        source = self.directory / "f32.drf"
        write(source, program_with_f32_semantics())
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 42, result.stderr)

    def test_f32_literals_round_directly_to_binary32(self):
        # This decimal is just below the midpoint between 0x3f800001 and
        # 0x3f800002. Rounding through binary64 first would land exactly on
        # the midpoint and then round up; correct binary32 rounding goes down.
        source = self.directory / "f32_rounding.drf"
        write(
            source,
            "i32 main() {\n"
            "    f32 x = 1.000000178813934326171874f;\n"
            "    f32 lower = 1.00000011920928955078125f;\n"
            "    f32 upper = 1.0000002384185791015625f;\n"
            "    if (x == lower) { return 42; }\n"
            "    if (x == upper) { return 7; }\n"
            "    return 1;\n"
            "}\n",
        )
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 42, result.stderr)

    def test_i8_signed_byte(self):
        source = self.directory / "i8.drf"
        write(
            source,
            "i8 narrow() {\n"
            "    i8 x = 127;\n"
            "    x = x + 1;\n"
            "    return x;\n"
            "}\n"
            "i8 add(i8 a, i8 b) {\n"
            "    return a + b;\n"
            "}\n"
            "i8 negate(i8 x) {\n"
            "    return -x;\n"
            "}\n"
            "i32 main() {\n"
            "    i8 n = narrow();\n"
            "    if (n != -128) { return 1; }\n"
            "    if (add(100, 20) != 120) { return 2; }\n"
            "    if (negate(5) != -5) { return 3; }\n"
            "    if (negate(-5) != 5) { return 4; }\n"
            "    i8 x = 200;\n"
            "    if (x != -56) { return 5; }\n"
            "    return 42;\n"
            "}\n",
        )
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 42, result.stderr)

    def test_f32_literal_suffixes(self):
        source = self.directory / "literals.drf"
        write(
            source,
            "i32 main() {\n"
            "    f32 a = .5f;\n"
            "    f32 b = 2e3F;\n"
            "    f32 c = 1f;\n"
            "    if (a == 0.5f) {\n"
            "        if (b == 2000.0f) {\n"
            "            if (c == 1.0f) {\n"
            "                return 42;\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "    return 7;\n"
            "}\n",
        )
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 42, result.stderr)

    def test_f32_assembly_uses_single_precision(self):
        source = self.directory / "f32_asm.drf"
        write(
            source,
            "i32 main() {\n"
            "    f32 a = 1.5f;\n"
            "    f32 b = 2.5f;\n"
            "    f32 c = a + b;\n"
            "    if (c > 1.0f) { return 0; }\n"
            "    return 1;\n"
            "}\n",
        )

        cases = {
            ("linux", "x86_64"): ["addss", "movss", ".long 0x"],
            ("linux", "arm64"): ["fadd s0, s0, s1", "fmov s0, w0", "str s0"],
        }
        for (target_os, target_arch), expected in cases.items():
            output = self.directory / ("%s-%s-f32.s" % (target_os, target_arch))
            result = tool(
                "emit-asm",
                source,
                "-o",
                output,
                "--target-os",
                target_os,
                "--target-arch",
                target_arch,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            text = " ".join(output.read_text(encoding="utf-8").split())
            for fragment in expected:
                self.assertIn(fragment, text,
                              "%s/%s missing %s" % (target_os, target_arch, fragment))

    def test_i64_binary_arithmetic_uses_64_bits(self):
        # i64 * i64 must not be truncated to 32 bits (issue #42).
        source = self.directory / "i64_arith.drf"
        write(
            source,
            "i32 main() {\n"
            "    i64 a = 100000;\n"
            "    i64 b = 100000;\n"
            "    i64 c = a * b;\n"
            "    i64 d = c / 100000;\n"
            "    if (d != 100000) { return 1; }\n"
            "    return 0;\n"
            "}\n",
        )
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 0, result.stderr)

    # ------------------------------------------------------------------
    # Configuration
    # ------------------------------------------------------------------

    def test_drift_toml_configuration(self):
        source = self.directory / "main.drf"
        write(source, program_exit(11))
        write(
            self.directory / "drift.toml",
            '[build]\n'
            'build_dir = "out"\n'
            'output_name = "app"\n'
            'keep_intermediates = false\n',
        )
        result = tool("build", source, cwd=self.directory)
        self.assertEqual(result.returncode, 0, result.stderr)
        executable = executable_name(self.directory / "out", "app")
        self.assertTrue(executable.exists())
        self.assertFalse((self.directory / "out" / "main.s").exists())
        self.assertEqual(subprocess.run([str(executable)], timeout=30).returncode, 11)

    def test_environment_overrides_build_directory(self):
        source = self.directory / "main.drf"
        write(source, program_exit(13))
        result = tool(
            "build",
            source,
            cwd=self.directory,
            env={"DRIFT_BUILD_DIR": "from-env"},
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        executable = executable_name(self.directory / "from-env", "main")
        self.assertTrue(executable.exists())

    def test_clean_removes_build_directory_only(self):
        source = self.directory / "main.drf"
        write(source, program_exit(1))
        build = self.directory / "build"
        self.assertEqual(tool("build", source, "-b", build).returncode, 0)
        self.assertTrue(build.exists())
        result = tool("clean", "-b", build, cwd=self.directory)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(build.exists())
        self.assertTrue(source.exists())

    # ------------------------------------------------------------------
    # Tool discovery and failures
    # ------------------------------------------------------------------

    def test_doctor_reports_toolchain(self):
        result = tool("doctor")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for label in ("Host OS:", "Host architecture:", "Target OS:",
                      "Target architecture:", "Assembler:", "Linker:",
                      "Toolchain status:"):
            self.assertIn(label, result.stdout)
        self.assertIn("available", result.stdout)

    def test_missing_assembler_is_reported(self):
        source = self.directory / "main.drf"
        write(source, program_exit(1))
        result = tool("build", source, "--assembler", "/definitely/missing-tool")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("assembler not found", result.stderr)

    def test_missing_linker_is_reported(self):
        source = self.directory / "main.drf"
        write(source, program_exit(1))
        result = tool("build", source, "--linker", "/definitely/missing-tool")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("linker not found", result.stderr)

    def test_gnu_as_rejected_for_non_elf_target(self):
        if IS_WINDOWS:
            self.skipTest("uses the POSIX GNU assembler")
        assembler = shutil.which("as")
        if not assembler:
            self.skipTest("as is not installed")
        source = self.directory / "main.drf"
        write(source, program_exit(1))
        result = tool("build", source, "--target-os", "windows",
                      "--assembler", assembler)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GNU as is only compatible with ELF", result.stderr)

    def test_raw_linker_is_rejected(self):
        if IS_WINDOWS:
            self.skipTest("POSIX ld path")
        linker = shutil.which("ld")
        if not linker:
            self.skipTest("ld is not installed")
        source = self.directory / "main.drf"
        write(source, program_exit(1))
        result = tool("build", source, "--linker", linker)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not supported directly", result.stderr)

    def _mock_tool(self, name, body):
        path = self.directory / name
        write(path, "#!/bin/sh\n" + body + "\n")
        path.chmod(path.stat().st_mode | stat.S_IXUSR)
        return path

    @unittest.skipIf(IS_WINDOWS, "POSIX shell wrappers")
    def test_mock_assembler_and_linker_are_invoked(self):
        real_cc = shutil.which("cc") or shutil.which("clang")
        if not real_cc:
            self.skipTest("a C compiler driver is not installed")
        log = self.directory / "tool.log"
        mock_assembler = self._mock_tool(
            "mock_assembler",
            'printf "AS %%s\\n" "$*" >> "%s"\nexec "%s" "$@"' % (log, real_cc),
        )
        mock_linker = self._mock_tool(
            "mock_linker",
            'printf "CC %%s\\n" "$*" >> "%s"\nexec "%s" "$@"' % (log, real_cc),
        )
        source = self.directory / "main.drf"
        write(source, program_exit(4))
        build = self.directory / "build"
        result = tool("build", source, "-b", build,
                      "--assembler", mock_assembler, "--linker", mock_linker)
        self.assertEqual(result.returncode, 0, result.stderr)
        text = log.read_text(encoding="utf-8")
        self.assertIn("AS ", text)
        self.assertIn("CC ", text)
        self.assertIn(".s", text)
        self.assertIn(".o", text)
        executable = executable_name(build, "main")
        self.assertEqual(subprocess.run([str(executable)], timeout=30).returncode, 4)

    @unittest.skipIf(IS_WINDOWS, "POSIX shell wrappers")
    def test_debug_mode_passes_debug_flag_to_tools(self):
        real_cc = shutil.which("cc") or shutil.which("clang")
        if not real_cc:
            self.skipTest("a C compiler driver is not installed")
        log = self.directory / "debug.log"
        mock_assembler = self._mock_tool(
            "mock_assembler",
            'printf "AS %%s\\n" "$*" >> "%s"\nexec "%s" "$@"' % (log, real_cc),
        )
        mock_linker = self._mock_tool(
            "mock_linker",
            'printf "CC %%s\\n" "$*" >> "%s"\nexec "%s" "$@"' % (log, real_cc),
        )
        source = self.directory / "main.drf"
        write(source, program_exit(6))
        result = tool("build", source, "-b", self.directory / "build",
                      "--debug", "--assembler", mock_assembler,
                      "--linker", mock_linker)
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = log.read_text(encoding="utf-8").splitlines()
        self.assertTrue(any(line.startswith("AS ") and "-g" in line.split()
                            for line in lines), lines)
        self.assertTrue(any(line.startswith("CC ") and "-g" in line.split()
                            for line in lines), lines)

    @unittest.skipIf(IS_WINDOWS, "POSIX shell wrappers")
    def test_assembler_failure_output_is_reported(self):
        mock_as = self._mock_tool(
            "bad_assembler",
            'echo "mock assembler rejected the input" >&2\nexit 3',
        )
        source = self.directory / "main.drf"
        write(source, program_exit(1))
        result = tool("build", source, "--assembler", mock_as)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("assembler failed", result.stderr)
        self.assertIn("exit code 3", result.stderr)
        self.assertIn("mock assembler rejected the input", result.stderr)

    @unittest.skipIf(IS_WINDOWS, "POSIX shell wrappers")
    def test_linker_failure_output_is_reported(self):
        mock_cc = self._mock_tool(
            "bad_linker",
            'echo "mock linker rejected the object" >&2\nexit 5',
        )
        source = self.directory / "main.drf"
        write(source, program_exit(1))
        result = tool("build", source, "--linker", mock_cc)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("linker failed", result.stderr)
        self.assertIn("exit code 5", result.stderr)
        self.assertIn("mock linker rejected the object", result.stderr)


    # ------------------------------------------------------------------
    # Import system tests
    # ------------------------------------------------------------------

    def test_import_single_module(self):
        source = self.directory / "import_single.drf"
        write(
            source,
            'import(\"maths\");\n'
            'i32 maths_sqrt(i32 x) {\n'
            '    return x / 2;\n'
            '}\n'
            'i32 main() {\n'
            '    i32 x = maths.sqrt(25);\n'
            '    return x;\n'
            '}\n',
        )
        # Provide the user module file so it can be resolved.
        write(self.directory / "maths.drf", "")
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 12, result.stderr)

    def test_import_multiple_modules(self):
        source = self.directory / "import_multi.drf"
        write(
            source,
            'import(\"maths\", \"io\");\n'
            'i32 maths_sqrt(i32 x) {\n'
            '    return x / 2;\n'
            '}\n'
            'i32 io_print(i32 x) {\n'
            '    return x;\n'
            '}\n'
            'i32 main() {\n'
            '    i32 x = maths.sqrt(36);\n'
            '    i32 y = io_print(7);\n'
            '    return x + y;\n'
            '}\n',
        )
        # Provide the user module files so they can be resolved.
        write(self.directory / "maths.drf", "")
        write(self.directory / "io.drf", "")
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 25, result.stderr)

    def test_import_duplicate_modules_no_error(self):
        source = self.directory / "import_dup.drf"
        write(
            source,
            'import(\"maths\", \"maths\");\n'
            'i32 maths_sqrt(i32 x) {\n'
            '    return x / 2;\n'
            '}\n'
            'i32 main() {\n'
            '    i32 x = maths.sqrt(30);\n'
            '    return x;\n'
            '}\n',
        )
        # Provide the user module file so it can be resolved.
        write(self.directory / "maths.drf", "")
        result = tool("run", source, cwd=self.directory)
        self.assertEqual(result.returncode, 15, result.stderr)

    def test_import_missing_module_fails(self):
        source = self.directory / "import_missing.drf"
        write(
            source,
            'import(\"std.nonexistent\");\n'
            'i32 main() {\n'
            '    return 0;\n'
            '}\n',
        )
        result = tool("build", source, cwd=self.directory)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("could not resolve module", result.stderr)

    def test_import_invalid_syntax_fails(self):
        source = self.directory / "import_bad.drf"
        write(
            source,
            'import maths;\n'
            'i32 main() {\n'
            '    return 0;\n'
            '}\n',
        )
        result = tool("build", source, cwd=self.directory)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("expected '(' after 'import' keyword", result.stderr)

    def test_import_missing_semicolon_fails(self):
        source = self.directory / "import_semi.drf"
        write(
            source,
            'import(\"maths\")\n'
            'i32 main() {\n'
            '    return 0;\n'
            '}\n',
        )
        # Provide the user module file so resolution succeeds,
        # then the missing semicolon is the error.
        write(self.directory / "maths.drf", "")
        result = tool("build", source, cwd=self.directory)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("expected ';' after import statement", result.stderr)


class MemoryManagementTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if BINARY is None or not Path(BINARY).exists():
            raise unittest.SkipTest("drift binary not found: %s" % BINARY)

    def setUp(self):
        self.directory = Path(tempfile.mkdtemp(prefix="drift-mem-"))

    def tearDown(self):
        shutil.rmtree(self.directory, ignore_errors=True)

    def _compile(self, source, name="prog.drf"):
        path = self.directory / name
        write(path, source)
        return tool("compile", path)

    def _build_and_run(self, source, name="prog.drf"):
        path = self.directory / name
        exe = executable_name(self.directory, "prog")
        write(path, source)
        b = tool("build", path, "-o", str(exe))
        self.assertEqual(b.returncode, 0, b.stderr + b.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=30)
        return r

    def test_heap_alloc_and_free(self):
        src = (
            "i32 main() {\n"
            "    i32! p = 42;\n"
            "    i32 v = *p;\n"
            "    free(p);\n"
            "    return v;\n"
            "}\n"
        )
        r = self._build_and_run(src)
        self.assertEqual(r.returncode, 42)

    def test_heap_copy_is_independent(self):
        # owning copy via explicit allocation (not implicit copy of owning var)
        src = (
            "i32 main() {\n"
            "    i32! a = 10;\n"
            "    i32! b = 20;\n"
            "    *a = 11;\n"
            "    i32 r = *b;\n"
            "    free(a);\n"
            "    free(b);\n"
            "    return r;\n"
            "}\n"
        )
        r = self._build_and_run(src)
        self.assertEqual(r.returncode, 20)

    def test_use_after_free_error(self):
        src = (
            "i32 main() {\n"
            "    i32! p = 1;\n"
            "    free(p);\n"
            "    return *p;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("use after free", (c.stderr + c.stdout).lower())

    def test_double_free_error(self):
        src = (
            "i32 main() {\n"
            "    i32! p = 1;\n"
            "    free(p);\n"
            "    free(p);\n"
            "    return 0;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("double free", (c.stderr + c.stdout).lower())

    def test_move_invalidates_source(self):
        src = (
            "i32 main() {\n"
            "    i32! a = 5;\n"
            "    i32! b = move(a);\n"
            "    i32 v = *a;\n"
            "    free(b);\n"
            "    return v;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("moved", (c.stderr + c.stdout).lower())

    def test_move_allows_use_of_new_owner(self):
        src = (
            "i32 main() {\n"
            "    i32! a = 7;\n"
            "    i32! b = move(a);\n"
            "    i32 v = *b;\n"
            "    free(b);\n"
            "    return v;\n"
            "}\n"
        )
        r = self._build_and_run(src)
        self.assertEqual(r.returncode, 7)

    def test_free_non_owning_pointer_error(self):
        src = (
            "i32 main() {\n"
            "    i32 x = 5;\n"
            "    i32* p = &x;\n"
            "    free(p);\n"
            "    return 0;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("non-owning", (c.stderr + c.stdout).lower())

    def test_address_of_and_deref(self):
        src = (
            "i32 main() {\n"
            "    i32 x = 10;\n"
            "    i32* p = &x;\n"
            "    *p = 20;\n"
            "    return x;\n"
            "}\n"
        )
        r = self._build_and_run(src)
        self.assertEqual(r.returncode, 20)

    def test_return_address_of_local_error(self):
        src = (
            "i32* bad() {\n"
            "    i32 x = 5;\n"
            "    return &x;\n"
            "}\n"
            "i32 main() {\n"
            "    i32* p = bad();\n"
            "    return 0;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("cannot return address of local", (c.stderr + c.stdout).lower())

    def test_return_heap_pointer_ok(self):
        src = (
            "i32! make() {\n"
            "    i32! p = 99;\n"
            "    return p;\n"
            "}\n"
            "i32 main() {\n"
            "    i32! p = make();\n"
            "    i32 v = *p;\n"
            "    free(p);\n"
            "    return v;\n"
            "}\n"
        )
        r = self._build_and_run(src)
        self.assertEqual(r.returncode, 99)

    def test_leak_error(self):
        src = (
            "i32 main() {\n"
            "    i32! p = 1;\n"
            "    return 0;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("goes out of scope", (c.stderr + c.stdout).lower())

class RuntimeTests(unittest.TestCase):
    """End-to-end tests for stdlib interfaces and the opt-in C runtime."""

    @classmethod
    def setUpClass(cls):
        if BINARY is None or not Path(BINARY).exists():
            raise unittest.SkipTest("drift binary not found: %s" % BINARY)
        compiler_root = Path(BINARY).resolve().parent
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

    @unittest.skipIf(IS_WINDOWS, "POSIX shell wrappers")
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


def main():
    global BINARY
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True,
                        help="path to the built drift executable")
    arguments, remaining = parser.parse_known_args()
    BINARY = Path(arguments.binary).resolve()
    unittest.main(argv=[sys.argv[0]] + remaining, verbosity=2)


if __name__ == "__main__":
    main()
