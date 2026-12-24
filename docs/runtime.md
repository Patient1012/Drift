# Runtime Architecture

Drift compiles to native assembly and links with a small, opt-in C runtime.
Programs that do not call standard-library functions need no Drift runtime
objects at all.

## Layers

```text
Drift source (std.io import, io.println("..."))
  -> std/io.drf              interface prototypes (single source of truth)
  -> compiler frontend       parses prototypes, mangles qualified call names
  -> codegen                 signature-driven call emission
  -> runtime_registry.c      component selection, C compilation, object cache
  -> runtime/io/io.c         portable std.io implementation (C11)
  -> runtime/os/<os>/io.c    OS write boundary
```

`src/core/driver.c` orchestrates the build: parse and resolve imports, load
interface prototypes, run ownership analysis, generate assembly, assemble the
program object, plan and compile the needed runtime objects, and pass all
objects to the compiler-driver linker.

## Interfaces and symbol mangling

Standard-library interfaces are declared in `src/std/*.drf` as prototypes with
a return type, qualified name, and typed parameters:

```drift
void io.print(str text);
void io.println(str text);
```

`src/modules/modules.c` reads these files, and the compiler emits calls to the
mangled symbol (`io.print` -> `io_print`). Platform symbol prefixes are applied
by the existing backend/target rules (for example, Mach-O prefixes `_`).
Codegen uses the parsed signature rather than a hardcoded list of functions.

## Component registry

`src/runtime/runtime_registry.c` maps each runtime component to its C source
files and the mangled symbols it exports:

| Component | Sources (relative to `runtime/`) | Symbols |
| --- | --- | --- |
| `io` | `io/io.c`, `os/<os>/io.c` | `io_print`, `io_println` |

The registry walks the AST for actually-referenced qualified call symbols and
selects only components whose exported symbols are used. An imported interface
whose symbol has no registered implementation produces a diagnostic naming the
component and symbol instead of an unresolved linker error.

## C ABI and ownership

Runtime functions are declared in `src/runtime/runtime.h`; the OS boundary is
declared in `src/runtime/os/os.h` and uses fixed-width integer types from
`<stdint.h>` and sizes from `<stddef.h>`.

- String literals are static, NUL-terminated byte sequences in read-only data.
  Runtime string parameters are borrowed `const char *`: the runtime never
  allocates, mutates, or frees them, and the caller retains ownership.
  Explicit string lengths belong to a future string representation milestone.
- `drift_os_write_stdout` and `drift_os_write_stderr` borrow `const void *` and
  write the full byte range, retrying on `EINTR` and partial writes. They
  return `0` on success or `-1` on failure.
- Because Drift has no exception or recoverable I/O error syntax yet, a failed
  stdout write or NULL string terminates the process with a diagnostic on
  stderr and a non-zero exit status.

## Discovery, environment variables, and cache

Discovery order for stdlib interfaces (`DRIFT_STDLIB_DIR` overrides):
1. `DRIFT_STDLIB_DIR`, if set
2. `<compiler_dir>/std`
3. `./std`

Discovery order for runtime sources (`DRIFT_RUNTIME_DIR` overrides):
1. `DRIFT_RUNTIME_DIR`, if set
2. `<compiler_dir>/runtime` (identified by `runtime.h`)
3. `./runtime` (identified by `runtime.h`)

Runtime sources are compiled with the configured C compiler driver (`-std=c11`)
into `<build_dir>/runtime/<target-triple>/`. Object files are reused when
up to date and rebuilt when any runtime source or shared header is newer.

## Supported targets

| Target | Runtime components | Status |
| --- | --- | --- |
| `x86_64-linux-gnu` | `io` | Implemented and verified end-to-end |
| `aarch64-linux-gnu` | — | No aarch64 sysroot available for verification |
| `x86_64-apple-macos`, `arm64-apple-macos` | — | Port not implemented (`os/macos/README.md`) |
| `x86_64-pc-windows-msvc`, `aarch64-pc-windows-msvc` | — | Port not implemented (`os/windows/README.md`) |

Calling `std.io` on an unsupported OS fails `drift build` with a diagnostic
naming the unsupported target OS. Assembly generation and cross-assembly
checks remain available for the listed targets.

## Future work

- OS ports for macOS and Windows (see `src/runtime/os/macos/README.md` and
  `src/runtime/os/windows/README.md`).
- Variadic formatting and additional stdlib components.
- Explicit string lengths in the string representation.
