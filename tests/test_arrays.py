"""End-to-end tests for fixed-size stack arrays (Drift 0.2.0).

Covers declaration, initializer lists, element read/write, compound
assignment on elements, subscript expressions in loops, and compile-time
diagnostics for out-of-bounds literal indices and invalid sizes. Explicitly
excludes stdlib array utilities such as arr.len.
"""

import shutil
import tempfile
import unittest
from pathlib import Path

import helpers
from helpers import tool, write


class ArrayTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if helpers.BINARY is None or not Path(helpers.BINARY).exists():
            raise unittest.SkipTest("drift binary not found: %s" % helpers.BINARY)

    def setUp(self):
        self.directory = Path(tempfile.mkdtemp(prefix="drift-array-tests-"))

    def tearDown(self):
        shutil.rmtree(self.directory, ignore_errors=True)

    def run_program(self, source, name="main.drf"):
        path = self.directory / name
        write(path, source)
        result = tool("run", path, cwd=self.directory)
        return result

    def run_exit(self, source, name="main.drf", expected=42):
        result = self.run_program(source, name)
        self.assertEqual(result.returncode, expected, result.stderr)
        return result

    def compile_error(self, source, expected, name="bad.drf"):
        path = self.directory / name
        write(path, source)
        result = tool("run", path, cwd=self.directory)
        self.assertNotEqual(result.returncode, 0, "expected an error but ran OK")
        self.assertIn(expected, result.stderr)

    # ------------------------------------------------------------------
    # Declaration and initialization
    # ------------------------------------------------------------------

    def test_declaration_with_initializer_list(self):
        source = (
            "i32 main() {\n"
            "    i32[4] a = {1, 2, 3, 4};\n"
            "    return a[0] + a[3] - 5;\n"
            "}\n"
        )
        self.run_exit(source, expected=0)

    def test_trailing_comma_in_initializer(self):
        source = (
            "i32 main() {\n"
            "    i32[3] a = {10, 20, 30,};\n"
            "    return a[2] - 30;\n"
            "}\n"
        )
        self.run_exit(source, expected=0)

    def test_empty_initializer_zero_fills(self):
        source = (
            "i32 main() {\n"
            "    i32[5] a = {};\n"
            "    return a[4];\n"
            "}\n"
        )
        self.run_exit(source, expected=0)

    def test_declaration_without_initializer_zero_fills(self):
        source = (
            "i32 main() {\n"
            "    i32[4] a;\n"
            "    return a[1];\n"
            "}\n"
        )
        self.run_exit(source, expected=0)

    def test_narrow_types_initializer(self):
        source = (
            "i32 main() {\n"
            "    i16[2] s = {100, -200};\n"
            "    i8[2] t = {-5, 6};\n"
            "    i32 i = 1;\n"
            "    s[i] -= 50;\n"
            "    t[0] = t[0] * 2;\n"
            "    if (s[0] != 100) { return 1; }\n"
            "    if (s[1] != -250) { return 2; }\n"
            "    if (t[0] != -10) { return 3; }\n"
            "    if (t[1] != 6) { return 4; }\n"
            "    return 0;\n"
            "}\n"
        )
        self.run_exit(source, expected=0)

    def test_float_initializer(self):
        source = (
            "i32 main() {\n"
            "    f64[2] f = {1.5, 2.25};\n"
            "    f[0] += 0.5;\n"
            "    if (f[0] != 2.0) { return 1; }\n"
            "    return 0;\n"
            "}\n"
        )
        self.run_exit(source, expected=0)

    def test_char_initializer(self):
        source = (
            "i32 main() {\n"
            "    char[3] c = {'a', 'b'};\n"
            "    c[2] = c[0] + 1;\n"
            "    return c[2] - 'b';\n"
            "}\n"
        )
        self.run_exit(source, expected=0)

    # ------------------------------------------------------------------
    # Read / write / compound assignment
    # ------------------------------------------------------------------

    def test_element_read_write_and_compound(self):
        source = (
            "i32 main() {\n"
            "    i32[4] a;\n"
            "    a[0] = 7;\n"
            "    a[1] = 12;\n"
            "    a[2] = a[0] + a[1];\n"
            "    i32 i = 3;\n"
            "    a[i] = a[2] * 2;\n"
            "    a[0] += 3;\n"
            "    return a[3] - a[2] + a[0];\n"
            "}\n"
        )
        self.run_exit(source, expected=29)

    def test_subscript_in_loop(self):
        source = (
            "i32 main() {\n"
            "    i32[3] src = {4, 5, 6};\n"
            "    i32[3] a;\n"
            "    i32 i = 0;\n"
            "    while (i < 3) {\n"
            "        a[i] = src[i] * 2;\n"
            "        i += 1;\n"
            "    }\n"
            "    i32* p = &a[1];\n"
            "    *p = 99;\n"
            "    return a[0] + a[1] + a[2];\n"
            "}\n"
        )
        self.run_exit(source, expected=119)

    def test_pointer_to_array_element(self):
        source = (
            "i32 main() {\n"
            "    i32 x = 10;\n"
            "    i32 y = 20;\n"
            "    i32*[2] p = {&x, &y};\n"
            "    *p[0] = 30;\n"
            "    i32* q = p[1];\n"
            "    *q = 40;\n"
            "    return x + y;\n"
            "}\n"
        )
        self.run_exit(source, expected=70)

    # ------------------------------------------------------------------
    # Enum constant as array size
    # ------------------------------------------------------------------

    def test_enum_constant_array_size(self):
        source = (
            "enum Size { N = 3 };\n"
            "i32 main() {\n"
            "    i32 a[N];\n"
            "    i32[3] src = {1, 2, 3};\n"
            "    i32 i = 0;\n"
            "    while (i < N) {\n"
            "        a[i] = src[i];\n"
            "        i += 1;\n"
            "    }\n"
            "    return a[2];\n"
            "}\n"
        )
        self.run_exit(source, expected=3)

    # ------------------------------------------------------------------
    # Compile-time diagnostics
    # ------------------------------------------------------------------

    def test_compile_time_index_out_of_bounds(self):
        self.compile_error(
            "i32 main() {\n    i32[3] a;\n    return a[3];\n}\n",
            "array index 3 out of bounds",
        )

    def test_compile_time_negative_index(self):
        self.compile_error(
            "i32 main() {\n    i32[3] a;\n    return a[-1];\n}\n",
            "array index -1 out of bounds",
        )

    def test_const_array_cannot_be_reassigned(self):
        self.compile_error(
            "i32 main() {\n    const i32[2] a = {1, 2};\n    a[0] = 3;\n    return 0;\n}\n",
            "cannot assign to const array",
        )

    def test_non_positive_size(self):
        self.compile_error(
            "i32 main() {\n    i32[0] a;\n    return 0;\n}\n",
            "array size must be positive",
        )

    def test_non_constant_size(self):
        self.compile_error(
            "i32 main() {\n    i32 n = 4;\n    i32[n] a;\n    return 0;\n}\n",
            "array size must be a constant expression",
        )

    def test_too_many_initializers(self):
        self.compile_error(
            "i32 main() {\n    i32[2] a = {1, 2, 3};\n    return 0;\n}\n",
            "too many initializers",
        )

    def test_multi_dimensional_rejected(self):
        self.compile_error(
            "i32 main() {\n    i32[2][2] a;\n    return 0;\n}\n",
            "multi-dimensional arrays are not supported",
        )

    def test_array_size_limit(self):
        self.compile_error(
            "i32 main() {\n    i32[70000] a;\n    return 0;\n}\n",
            "exceeds maximum size",
        )

    def test_array_not_supported_as_parameter(self):
        self.compile_error(
            "void f(i32[2] x) {}\n"
            "i32 main() {\n    return 0;\n}\n",
            "array types are not supported as function parameters",
        )

    def test_array_not_supported_as_return(self):
        self.compile_error(
            "i32[2] f() { i32[2] a; return a; }\n"
            "i32 main() {\n    return 0;\n}\n",
            "array types are not supported as function return types",
        )

    # ------------------------------------------------------------------
    # Cross-target assembly (ARM64 assembles; runtime links on Linux x86-64 only)
    # ------------------------------------------------------------------

    def test_arm64_assembly_assembles(self):
        source = self.directory / "main.drf"
        write(source, "i32 main() { i32[4] a = {1, 2, 3, 4}; return a[2] + a[0]; }\n")
        output = self.directory / "main-arm64.s"
        result = tool(
            "emit-asm", source, "-o", output,
            "--target-arch", "arm64", "--target-os", "linux",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        assembly = output.read_text(encoding="utf-8")
        self.assertIn("main:", assembly)
        self.assertIn("movz", assembly)



