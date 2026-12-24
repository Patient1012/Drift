# macOS runtime port (not yet implemented)

`os/macos/io.c` is not present, so Drift does not currently compile or link
runtime components for `macos` targets. `import("std.io")` on a macOS target
fails with a diagnostic naming the unsupported target OS instead of emitting an
executable with unresolved `io_print` / `io_println` symbols.

Implementing this port requires:

- `os/macos/io.c` implementing `drift_os_write_stdout` and
  `drift_os_write_stderr` from `../os.h` using `write(2)` with EINTR/partial
  write handling (Mach-O prefixes C symbols with `_`, which the compiler's
  `platform_symbol()` already emits).
- Verification on macOS (or with a macOS sysroot and linker), including
  cross-compilation checks and end-to-end execution.

Until that work is done, macOS is assembly-generation / cross-assembly-check
only; runtime linking is unsupported.
