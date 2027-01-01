"""End-to-end tests for Drift memory management (heap, move, free, pointers)."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

import helpers
from helpers import executable_name, tool, write


class MemoryManagementTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if helpers.BINARY is None or not Path(helpers.BINARY).exists():
            raise unittest.SkipTest("drift binary not found: %s" % helpers.BINARY)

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


class NullabilityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if helpers.BINARY is None or not Path(helpers.BINARY).exists():
            raise unittest.SkipTest("drift binary not found: %s" % helpers.BINARY)

    def setUp(self):
        self.directory = Path(tempfile.mkdtemp(prefix="drift-null-"))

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

    def test_null_literal_compiles(self):
        src = (
            "i32 main() {\n"
            "    i32*? p = null;\n"
            "    return 0;\n"
            "}\n"
        )
        r = self._build_and_run(src)
        self.assertEqual(r.returncode, 0)

    def test_non_nullable_pointer_deref_still_works(self):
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

    def test_nullable_pointer_assigned_null_is_ok(self):
        src = (
            "i32 main() {\n"
            "    i32 x = 7;\n"
            "    i32*? p = &x;\n"
            "    p = null;\n"
            "    return 0;\n"
            "}\n"
        )
        r = self._build_and_run(src)
        self.assertEqual(r.returncode, 0)

    def test_deref_nullable_pointer_is_error(self):
        src = (
            "i32 main() {\n"
            "    i32*? p = null;\n"
            "    i32 v = *p;\n"
            "    return v;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("dereference", (c.stderr + c.stdout).lower())
        self.assertIn("null", (c.stderr + c.stdout).lower())

    def test_store_through_nullable_pointer_is_error(self):
        src = (
            "i32 main() {\n"
            "    i32*? p = null;\n"
            "    *p = 5;\n"
            "    return 0;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("store", (c.stderr + c.stdout).lower())

    def test_assign_null_to_non_nullable_pointer_is_error(self):
        src = (
            "i32 main() {\n"
            "    i32* p = null;\n"
            "    return 0;\n"
            "}\n"
        )
        c = self._compile(src)
        self.assertNotEqual(c.returncode, 0)
        self.assertIn("non-nullable", (c.stderr + c.stdout).lower())

    def test_initialize_nullable_with_variable_address_ok(self):
        src = (
            "i32 main() {\n"
            "    i32 x = 3;\n"
            "    i32*? p = &x;\n"
            "    return 0;\n"
            "}\n"
        )
        # A real address may be stored in a nullable pointer (no deref since
        # the type is nullable).
        r = self._build_and_run(src)
        self.assertEqual(r.returncode, 0)

