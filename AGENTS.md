# Drift — agent notes

A small, portable C11 native compiler for the Drift language. It lexes/parses
Drift source, runs ownership diagnostics, emits x86-64 or ARM64 assembly, and
drives the host assembler/linker into a native executable. No LLVM.

## Build

There is no Makefile at the repo root. Build inside `src/`:

```bash
cd src
make            # produces ./drift  (drift.exe on Windows)
```

Requires a system assembler (`as` or `clang`) and a compiler-driver linker
(`cc`, `clang`, or `gcc`). C11 (`-std=c11`, `-Wall -Wextra`).

CMake alternative (what CI uses):

```bash
cmake -S src -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The CMake build copies `std/` and `runtime/` beside the binary so tests can run
from an out-of-tree build; `make` from `src/` runs in place.

## Test

```bash
cd src
make test   # python3 ../tests/run_tests.py --binary ./drift  (62 tests)
```

The suite is Python `unittest` in `tests/` (`test_drift.py`, `test_memory.py`,
`test_runtime.py`, `helpers.py`). You must build `./drift` first — tests fail
to set up (skip) without the binary.

Run from the repo root with an explicit binary path:

```bash
python3 tests/run_tests.py --binary src/drift
```

Some tests skip on Windows or when `clang`/`as`/`ld` is absent; the
cross-assembly test only runs on Linux.

## Run the compiler

Binary: `src/drift` (build it first). Commands:

```bash
./drift build examples/return42.drf -o return42
./drift run examples/functions.drf
./drift compile examples/return42.drf --target-arch x86_64 --target-os linux
./drift emit-asm examples/return42.drf -o out.s
./drift doctor        # detected toolchain (assembler/linker/targets)
./drift version
./drift help          # lists build, run, compile, emit-asm, clean, doctor
./drift clean -b <build_dir>
```

`drift run` builds into a temp directory and removes it afterwards. `drift
build` keeps intermediates (`.s`, `.o`) by default; disable with
`--no-keep-intermediates` or `keep_intermediates = false` in `drift.toml`.

## Configuration

Precedence: `drift.toml` < environment variables < command-line flags. Set
target, assembler, linker, build dir, and debug mode per project or invocation.
Relevant env var: `DRIFT_BUILD_DIR`.

## Architecture — where to make changes

`src/core/drift.h` — shared types, AST, globals, declarations  
`src/core/driver.c` — `main()`, CLI parsing, build/run/clean/doctor  
`src/core/lexer.c` — source to tokens  
`src/core/parser.c` — tokens to AST  
`src/core/analysis.c` — ownership/move/free/defer diagnostics  
`src/codegen/codegen.c` — shared helpers (labels, locals, frame, type inference)  
`src/codegen/x86.c` — x86-64 backend  
`src/codegen/arm.c` — ARM64 backend  
`src/modules/` — stdlib discovery and `.drf` prototype loading  
`src/runtime/` — C runtime components  
`src/std/io.drf, maths.drf, str.drf` — prototype-only stdlib interfaces  
`src/toolchain/` — host/target detection, tool discovery, assemble/link, config

Typical change recipe: token in `lexer.c` → AST node in `drift.h` → parse in
`parser.c` → ownership rules in `analysis.c` → codegen in **both** `x86.c`
and `arm.c` → end-to-end test in `tests/`. Updating only one backend is the
most common mistake.

## Targets and runtime limits

Assembly can be generated for Linux/macOS/Windows × x86-64/ARM64, but the
runtime (std.io, etc.) is implemented and verified **only for Linux x86-64**.
macOS/Windows runtime linking is not yet supported — do not add stdlib
features assuming they link on those targets.

Programs that call no stdlib functions link without any Drift runtime. When
`import("std.io")` is used, only the required C runtime component is compiled
and linked; objects are cached under `<build_dir>/runtime/<target-triple>/`.

## Git and artifacts

Ignored and safe to leave: `src/drift` (binary), `src/build/`, `*.s`,
`*.o`, `__pycache__/`. Root-level built examples (`return42`, `arithmetic`, …)
are also ignored. `src/example` is a tracked binary — do not rebuild over it
unless you intend to commit the change.

## Common mistakes to avoid

- Running `make` at the repo root: there is no root Makefile; build in `src/`.
- Running tests before building `./drift`.
- Looking for LLVM/IR: none exists; the compiler emits assembly directly.
- Treating `guide.md` as the Drift spec: it describes MiniC, a simpler teaching
  compiler. Drift supports `i8`/`i16`/`i32`/`i64`/`char`/`bool`/`f32`/`f64`;
  `README.md` and `src/README.md` are authoritative.
- Changing codegen for only one architecture.

## CI

`.github/workflows/ci.yml`: Linux, macOS, Windows; configure/build/test with
CMake + ctest on push, PR, and dispatch.

## Versioning

See `version.md`. Pre-`1.0.0` the roadmap is a checklist of planned features;
after `1.0.0`, Drift follows Semantic Versioning (minor/patch releases stay
backwards compatible). Development principles: predictable behaviour, explicit
memory management, strong compile-time diagnostics, minimal unnecessary
complexity, reliable documented stdlib, long-term backwards compatibility after
`1.0.0`. These principles constrain what changes are acceptable — do not add
hidden control flow, implicit semantics, or breaking changes before 1.0.0.