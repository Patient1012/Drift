"""End-to-end tests for C-style enum declarations and enumerator constants."""

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import helpers
from helpers import tool, write


class EnumTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if helpers.BINARY is None or not Path(helpers.BINARY).exists():
            raise unittest.SkipTest("drift binary not found: %s" % helpers.BINARY)

    def setUp(self):
        self.directory = Path(tempfile.mkdtemp(prefix="drift-enum-tests-"))

    def tearDown(self):
        shutil.rmtree(self.directory, ignore_errors=True)

    def run_program(self, source, name="main.drf"):
        path = self.directory / name
        write(path, source)
        result = tool("run", path, cwd=self.directory)
        self.assertEqual(result.returncode, 42, result.stderr)
        return result

    def compile_error(self, source, expected, name="bad.drf"):
        path = self.directory / name
        write(path, source)
        result = tool("build", path, cwd=self.directory)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(expected, result.stderr)

    def test_enum_auto_increment_and_variables(self):
        self.run_program(
            "enum Color {\n"
            "    RED,\n"
            "    GREEN,\n"
            "    BLUE,\n"
            "};\n"
            "i32 main() {\n"
            "    enum Color c = RED;\n"
            "    if (RED != 0) { return 1; }\n"
            "    if (GREEN != 1) { return 2; }\n"
            "    if (BLUE != 2) { return 3; }\n"
            "    if (c != 0) { return 4; }\n"
            "    c = GREEN;\n"
            "    if (c != 1) { return 5; }\n"
            "    return 42;\n"
            "}\n"
        )

    def test_enum_explicit_values_and_constant_expressions(self):
        self.run_program(
            "enum First {\n"
            "    LOW = -2,\n"
            "    HIGH = 70000,\n"
            "    AFTER_HIGH,\n"
            "};\n"
            "enum Second {\n"
            "    BASE = HIGH + 2,\n"
            "    NEXT,\n"
            "    HALF = BASE / 2,\n"
            "};\n"
            "i32 main() {\n"
            "    if (LOW != -2) { return 1; }\n"
            "    if (HIGH != 70000) { return 2; }\n"
            "    if (AFTER_HIGH != 70001) { return 3; }\n"
            "    if (BASE != 70002) { return 4; }\n"
            "    if (NEXT != 70003) { return 5; }\n"
            "    if (HALF != 35001) { return 6; }\n"
            "    return 42;\n"
            "}\n"
        )

    def test_enum_in_functions_structs_and_loops(self):
        self.run_program(
            "enum Color {\n"
            "    RED,\n"
            "    GREEN,\n"
            "    BLUE,\n"
            "};\n"
            "enum Color next(enum Color c) {\n"
            "    return c + 1;\n"
            "}\n"
            "struct Entry {\n"
            "    enum Color color;\n"
            "    i32 count;\n"
            "};\n"
            "i32 main() {\n"
            "    enum Color c = next(RED);\n"
            "    if (c != GREEN) { return 1; }\n"
            "    struct Entry e;\n"
            "    e.color = BLUE;\n"
            "    e.count = 5;\n"
            "    if (e.color != 2) { return 2; }\n"
            "    if (e.count != 5) { return 3; }\n"
            "    i32 total = 0;\n"
            "    for (enum Color i = RED; i < BLUE + 1; i = i + 1) {\n"
            "        total += i;\n"
            "    }\n"
            "    if (total != 3) { return 4; }\n"
            "    const enum Color fixed = GREEN;\n"
            "    if (fixed != 1) { return 5; }\n"
            "    f64 as_float = BLUE;\n"
            "    if (as_float != 2.0) { return 6; }\n"
            "    return 42;\n"
            "}\n"
        )

    def test_enum_pointer_and_local_shadowing(self):
        # ARM64 codegen does not yet implement &/*, so this runs on x86-64.
        doctor = tool("doctor")
        if "x86_64" not in doctor.stdout:
            self.skipTest("pointer codegen test requires an x86-64 host")
        self.run_program(
            "enum Color {\n"
            "    RED,\n"
            "    GREEN,\n"
            "    BLUE,\n"
            "};\n"
            "i32 main() {\n"
            "    enum Color c = GREEN;\n"
            "    enum Color *p = &c;\n"
            "    if (*p != 1) { return 1; }\n"
            "    *p = BLUE;\n"
            "    if (c != 2) { return 2; }\n"
            "    i32 BLUE = 99;\n"
            "    if (BLUE != 99) { return 3; }\n"
            "    return 42;\n"
            "}\n"
        )

    def test_enum_cross_target_assembly(self):
        if sys.platform.startswith("linux") is False:
            self.skipTest("cross-assembly check runs on the Linux CI job")
        clang = shutil.which("clang")
        if not clang:
            self.skipTest("clang is not installed")
        source = (
            "enum Level {\n"
            "    LOW = 1,\n"
            "    HIGH = 70000,\n"
            "};\n"
            "enum Level scale(enum Level x) {\n"
            "    return x + LOW;\n"
            "}\n"
            "i32 main() {\n"
            "    enum Level v = scale(HIGH);\n"
            "    if (v == LOW) { return 1; }\n"
            "    return 42;\n"
            "}\n"
        )
        path = self.directory / "enum.drf"
        write(path, source)

        for arch, triple in (("x86_64", "x86_64-linux-gnu"),
                             ("arm64", "aarch64-linux-gnu")):
            assembly = self.directory / ("enum-%s.s" % arch)
            result = tool("emit-asm", path, "-o", assembly,
                          "--target-os", "linux", "--target-arch", arch)
            self.assertEqual(result.returncode, 0, result.stderr)
            text = assembly.read_text(encoding="utf-8")
            self.assertNotIn("enum Level:", text)
            self.assertIn("main:", text)
            obj = self.directory / ("enum-%s.o" % arch)
            assembled = subprocess.run(
                [clang, "--target=" + triple, "-c", str(assembly), "-o", str(obj)],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=60,
            )
            self.assertEqual(assembled.returncode, 0,
                             "%s: %s" % (triple, assembled.stderr))
            self.assertTrue(obj.exists())

    def test_duplicate_enumerator_is_error(self):
        self.compile_error(
            "enum A { X, X };\n"
            "i32 main() { return 0; }\n",
            "redefinition of enumerator 'X'",
        )
        self.compile_error(
            "enum A { X };\n"
            "enum B { X };\n"
            "i32 main() { return 0; }\n",
            "redefinition of enumerator 'X'",
        )

    def test_duplicate_enum_tag_is_error(self):
        self.compile_error(
            "enum A { X };\n"
            "enum A { Y };\n"
            "i32 main() { return 0; }\n",
            "redefinition of enum 'A'",
        )

    def test_undefined_enum_type_is_error(self):
        self.compile_error(
            "i32 main() {\n"
            "    enum Missing x = 0;\n"
            "    return x;\n"
            "}\n",
            "undefined enum 'Missing'",
        )

    def test_undefined_enumerator_in_value_expression_is_error(self):
        self.compile_error(
            "enum A { X = UNKNOWN };\n"
            "i32 main() { return 0; }\n",
            "undefined enumerator 'UNKNOWN'",
        )

    def test_division_by_zero_in_enumerator_value_is_error(self):
        self.compile_error(
            "enum A { X = 1 / 0 };\n"
            "i32 main() { return 0; }\n",
            "division by zero in enum constant expression",
        )

    def test_enum_syntax_errors(self):
        self.compile_error(
            "enum { X };\n"
            "i32 main() { return 0; }\n",
            "expected enum name after 'enum'",
        )
        self.compile_error(
            "enum A X };\n"
            "i32 main() { return 0; }\n",
            "expected '{' after enum name 'A'",
        )
        self.compile_error(
            "enum A { X }\n"
            "i32 main() { return 0; }\n",
            "expected ';' but found",
        )
        self.compile_error(
            "enum A { 1 };\n"
            "i32 main() { return 0; }\n",
            "expected enumerator name in enum 'A'",
        )

    def test_const_enum_cannot_be_reassigned(self):
        self.compile_error(
            "enum A { X, Y };\n"
            "i32 main() {\n"
            "    const enum A a = X;\n"
            "    a = Y;\n"
            "    return 0;\n"
            "}\n",
            "cannot assign to const variable 'a'",
        )
