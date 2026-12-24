# Windows runtime port (not yet implemented)

`os/windows/io.c` is not present, so Drift does not currently compile or link
runtime components for `windows` targets. `import("std.io")` on a Windows
target fails with a diagnostic naming the unsupported target OS instead of
emitting an executable with unresolved `io_print` / `io_println` symbols.

Implementing this port requires more than an `os/windows/io.c` file:

- A Win32 console write implementation of `drift_os_write_stdout` and
  `drift_os_write_stderr` (e.g. `GetStdHandle` + `WriteFile`, or `write(2)`
  through a MinGW CRT).
- An agreement on the calling convention between generated code and the C
  runtime. The current Windows x86-64 backend uses a SysV-like internal
  calling convention, not the Microsoft x64 ABI used by MSVC and MinGW C
  objects, so linking C runtime objects with generated Windows objects is not
  ABI-compatible today.

Until those pieces are implemented and verified on Windows, Windows is
assembly-generation / cross-assembly-check only; runtime linking is
unsupported.
