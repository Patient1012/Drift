# Drift compiler implementation

A portable C11 native compiler for the Drift language: it lexes and parses
Drift source, runs ownership diagnostics, emits x86-64 or ARM64 assembly, and
drives the host assembler and linker. For installation, CLI usage, language
overview, and configuration, see [../README.md](../README.md).

## Layout

```
core/
  drift.h           shared types, AST, globals, and declarations
  driver.c          main(), CLI parsing, build/run/clean/doctor orchestration
  lexer.c           source text to tokens
  parser.c          tokens to AST
  analysis.c        compile-time ownership and lifetime diagnostics
codegen/
  codegen.c         shared helpers: labels, locals, frame, type inference
  x86.c             x86-64 backend
  arm.c             ARM64 backend
modules/
  modules.h/.c      stdlib discovery and .drf interface prototype loading
runtime/
  runtime.h         C ABI declarations for runtime components
  runtime_registry.h/.c  component selection, caching, C compilation
  io/io.c           portable std.io implementation
  os/os.h           OS write boundary
  os/linux/io.c     Linux write(2) implementation
  os/macos/, os/windows/  port status (not implemented)
std/
  io.drf, maths.drf, str.drf  stdlib interface prototypes
toolchain/
  toolchain.c       host/target detection, tool discovery, assemble/link
  config.c          drift.toml and environment configuration
  path_utils.c      shared directory path normalisation
  platform_common.c host-independent platform naming helpers
  platform_posix.c  POSIX paths and process execution
  platform_windows.c Windows paths and CreateProcess
```

Stdlib interfaces are prototype-only `.drf` files (for example,
`void io.println(str text);`). The compiler parses them to learn the mangled
symbol (`io_println`) and signature, then compiles and links only the runtime
components whose symbols the program actually calls. Runtime objects are cached
under `<build_dir>/runtime/<target-triple>/` and rebuilt when their sources
change. See `docs/Compiler/runtime.md` in the Drift-Docs repository for the
runtime architecture.

## Pipeline

`driver.c` connects the stages:

1. `lexer.c` -> `parser.c` produces the AST.
2. `analysis.c` checks heap ownership, moves, frees, and `defer` usage.
3. `modules.c` resolves imports and loads `.drf` prototypes.
4. `codegen.c` plus `x86.c` or `arm.c` emits assembly for the target.
5. `runtime_registry.c` builds the required runtime objects with the host C
   driver, then `toolchain.c` assembles and links the executable.

A good reading order is `drift.h`, `lexer.c`, `parser.c`, `analysis.c`,
`codegen.c`, `x86.c`/`arm.c`, `toolchain.c`, `config.c`, `driver.c`.

## Extending the compiler

Most features touch a small set of stages:

| Change | Where to look |
| --- | --- |
| New keyword or operator | `DriftTokenType`, `next_token`, `token_type_name` in `lexer.c` |
| New syntax shape | `NodeType`, `struct ASTNode` in `drift.h`, `parse_*` in `parser.c` |
| New ownership rule | `analyze_stmt` / `analyze_expr` in `analysis.c` |
| New local/frame handling | `scan_locals` / `add_local` / `prepare_frame` in `codegen.c` |
| New instruction | `generate_x86_*` in `x86.c` **and** `generate_arm_*` in `arm.c` |
| New CLI option or command | `parse_options` and `drift_main` in `driver.c` |

The usual recipe is: add the token, extend the AST, parse it, teach
`scan_locals` about any new declarations, implement code generation in both
backends, then add an end-to-end test in `../tests/run_tests.py`. Updating only
one backend is the most common mistake.

## Build and test

```sh
make          # builds ./drift (or drift.exe on Windows)
make test     # runs ../tests/run_tests.py against ./drift
```

CMake is also supported: `cmake -S . -B build && cmake --build build`, with
CTest registering the same test suite.
