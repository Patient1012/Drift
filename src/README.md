# Simplified Drift compiler

A small native compiler for the Drift programming language. It parses Drift
source, generates x86-64 or ARM64 assembly, and drives the host platform's
assembler and linker to produce a native executable.

The compiler is portable C11. Linux, macOS, and Windows builds share the same
frontend and backends; only process execution and path handling are
platform-specific.

```
core/
  main.c            program entry point (calls drift_main)
  driver.c          commands, option parsing, build/run/clean/doctor orchestration
  lexer.c           turns source text into tokens
  parser.c          turns tokens into an AST (including while/for loops)
  analysis.c        compile-time ownership and lifetime diagnostics
  drift.h           shared types and declarations
codegen/
  codegen.c         shared helpers: labels, locals, frame, type inference
  x86.c             x86-64 backend (including while/for codegen)
  arm.c             ARM64 backend (including while/for codegen)
modules/
  modules.c         stdlib discovery and .drf interface prototype loading
runtime/
  runtime.h         C ABI declarations implemented by runtime components
  runtime_registry.c component registry, selection, caching, C compilation
  io/io.c           portable std.io implementation
  os/os.h           operating-system write boundary
  os/linux/io.c     Linux write(2) implementation
  os/macos/         port status (not implemented)
  os/windows/       port status (not implemented)
std/
  io.drf            std.io interface prototypes
toolchain/
  toolchain.c       host/target detection, tool discovery, assemble/link invocation
  config.c          drift.toml and environment configuration
  platform_posix.c  POSIX paths, process execution, tool lookup
  platform_windows.c Windows paths, CreateProcess, tool lookup
```

Stdlib interfaces live in `std/*.drf` as prototypes (for example,
`void io.println(str text);`). The compiler parses them to know the mangled
symbol (`io_println`) and signature, and selects runtime components only for
symbols the program actually calls. See `../docs/Compiler/runtime.md` in the Drift-Docs repository for the runtime
architecture, caching, and supported targets.

## Requirements

Drift does not ship an assembler or linker. It uses the native tools already
installed on the machine.

| Host | Default assembler | Default linker driver | Object format |
| --- | --- | --- | --- |
| Linux | `as` (GNU), else `clang` / `cc` | `cc`, `clang`, or `gcc` | ELF |
| macOS | `clang`, else `cc` | `clang`, else `cc` | Mach-O |
| Windows | `clang`, `gcc`, or `cc` | `clang`, `gcc`, or `cc` | COFF |

The linker must be a **compiler driver** (`cc`, `clang`, or `gcc`), because the
driver supplies the C runtime startup files and platform libraries. Raw
linkers such as `ld`, `ld.lld`, `lld-link`, and `link.exe` are rejected with a
clear error.

GNU `as` is only accepted for ELF targets. For macOS and Windows targets,
configure `clang` as the assembler (or use a driver that understands the
target).

Run `drift doctor` to see what was detected:

```sh
$ drift doctor
Drift 0.3.0
Host OS:             linux
Host architecture:   x86_64
Target OS:           linux
Target architecture: x86_64
Object format:       ELF
Assembler:           /usr/bin/as (GNU assembler)
Linker:              /usr/bin/cc (compiler driver)
...
Toolchain status:    available
Problems:            none
```

## Build

With `make`:

```sh
make
```

This produces `drift` (and a compatibility copy named `minicc`).

With CMake:

```sh
cmake -S . -B build
cmake --build build
```

CMake also registers the end-to-end test suite with CTest.

## Commands

```text
drift build <file>          Compile, assemble, and link a native executable.
drift compile <file>        Emit assembly to stdout (or to --output).
drift emit-asm <file>       Write assembly to the build directory (or --output).
drift run <file> [-- args]  Build and run the program, forwarding its exit code.
drift clean                 Remove generated build artifacts.
drift doctor                Report detected tools and configuration problems.
drift version               Print the compiler version.
drift help                  Show the full command reference.
```

Common options:

```text
-o, --output <path>          Output path ('-' means stdout for emit-asm/compile)
-b, --build-dir <dir>        Build output directory (default: build)
    --target-os <os>         linux, macos, windows
    --target-arch <arch>     x86_64, arm64
    --assembler <path>       Explicit assembler executable or name
    --linker <path>          Explicit linker driver executable or name
    --config <path>          Configuration file (default: drift.toml)
    --keep-intermediates     Keep generated .s and object files
    --no-keep-intermediates  Remove intermediate files after building
    --debug                  Select debug build mode
    --release                Select release build mode
-v, --verbose                Print toolchain details during run
-h, --help                   Show help
-V, --version                Print the version
```

### Examples

Build an executable under `build/`:

```sh
drift build examples/return42.drf
./build/return42
```

Compile and run, forwarding the program's exit code:

```sh
drift run examples/return42.drf
echo $?          # 42
```

Pass arguments to the program after `--`:

```sh
drift run program.drf -- first second
```

Emit assembly only:

```sh
drift emit-asm program.drf -o program.s
drift compile program.drf > program.s
```

Choose a target explicitly:

```sh
drift build program.drf --target-os linux --target-arch arm64
```

Keep the intermediate `.s` and object file:

```sh
drift build program.drf --keep-intermediates
```

Remove generated artifacts:

```sh
drift clean
drift clean -b out
```

### Legacy interface

The original single-command interface still works and emits assembly to
stdout:

```sh
drift program.drf
drift -arch x86_64 program.drf
drift -arch arm64 program.drf
drift -macos program.drf
```

`-macos` is equivalent to targeting macOS with the current architecture.

## Build output

By default artifacts are written under `build/`:

```
build/
  program.s       generated assembly (kept with --keep-intermediates)
  program.o       object file (ELF/Mach-O; .obj on COFF)
  program         executable (program.exe on Windows)
  runtime/
    <triple>/     cached runtime component objects (only when needed)
```

Programs that do not call stdlib functions do not compile or link any runtime
objects. For programs that do, `DRIFT_STDLIB_DIR` and `DRIFT_RUNTIME_DIR`
override the compiler-relative `std/` and `runtime/` directories.

`run` builds in a temporary directory and removes it afterwards, so a plain
`drift run` does not leave build output behind. Passing
`--keep-intermediates` makes `run` use the normal build directory and keep the
artifacts.

## Configuration

Drift reads an optional `drift.toml` from the current working directory. Keys
may appear at the top level or under `[target]`, `[toolchain]`, or `[build]`
sections (sections are accepted and ignored). Unknown keys are ignored so
newer project files remain readable.

```toml
[build]
build_dir = "out"
output_name = "app"
keep_intermediates = false
debug = true

[target]
target_os = "linux"
target_arch = "arm64"

[toolchain]
assembler = "clang"
linker = "clang"
```

Recognized keys:

| Key | Aliases | Meaning |
| --- | --- | --- |
| `target_os` | `os` | `linux`, `macos`/`darwin`, `windows` |
| `target_arch` | `arch`, `architecture` | `x86_64`/`amd64`/`x64`, `arm64`/`aarch64` |
| `assembler` | | Assembler executable or name |
| `linker` | | Linker driver executable or name |
| `build_dir` | `output_dir`, `out_dir` | Build output directory |
| `output_name` | `output` | Executable file name (without suffix) |
| `keep_intermediates` | `keep_asm` | Keep `.s` and object files |
| `debug` | | Add debug information (`-g`) and mark debug mode |

Environment variables override `drift.toml`:

```text
DRIFT_TARGET_OS, DRIFT_TARGET_ARCH, DRIFT_ASSEMBLER, DRIFT_LINKER,
DRIFT_BUILD_DIR, DRIFT_OUTPUT_NAME, DRIFT_KEEP_INTERMEDIATES,
DRIFT_DEBUG, DRIFT_CONFIG, DRIFT_STDLIB_DIR, DRIFT_RUNTIME_DIR
```

Command-line options override both. Precedence is:

```
defaults  <  drift.toml  <  environment  <  command line
```

## Cross-compilation

`--target-os` / `--target-arch` change the assembly dialect and the
`--target=` triple passed to `clang`. Drift can generate and assemble objects
for all six OS/architecture combinations when a suitable clang is installed.

Actual linking and execution of a foreign target still require that target's
sysroot, runtime libraries, and linker. In those cases `drift doctor` reports
cross-compilation and warns that a matching sysroot/toolchain must be
available. Drift does not bundle or download a cross toolchain.

Runtime components are currently implemented for Linux only. Calling
`std.io` on a macOS or Windows target is rejected during `drift build` with a
diagnostic naming the unsupported target OS, rather than emitting an
executable with unresolved symbols. See `../docs/Compiler/runtime.md` in the Drift-Docs repository.

Windows support is native only: the compiler emits COFF and links with the
Windows C runtime through `clang`/`gcc`/`cc`. The x86-64 backend uses its own
consistent internal calling convention (not the full Microsoft x64 ABI), so
externally provided libraries that depend on the Windows ABI are not
supported yet.

## Tests

The end-to-end suite drives the real CLI and is written in Python 3:

```sh
python3 tests/run_tests.py --binary ./drift
```

or, from this directory:

```sh
make test
```

The suite covers CLI parsing, target-specific assembly, real assembling and
linking when tools are available, executable generation and exit codes, paths
with spaces, configuration precedence, tool discovery, `doctor` reporting, and
error propagation. Mock tools verify the exact assembler/linker invocation and
failure reporting. Cross-assembly of all six targets is checked with `clang`
when it is available.

CI runs the suite on Linux, macOS, and Windows (MinGW). See
`.github/workflows/ci.yml`.

## Language

```c
i32 main() {
    i32 x = 5;
    i32 y = 7;

    if (x < y) {
        return x + y;
    }

    return 0;
}
```

Supported types:

- `i32` — 32-bit signed integer
- `i16` — 16-bit signed integer (sign-extended on load, truncated on store)
- `char` — signed C-style 8-bit character
- `f32` — 32-bit IEEE 754 binary32
- `f64` — 64-bit IEEE 754 binary64 (C `double`)

Supported: `+ - * /`, `< > == !=`, integer, floating-point (`1.5`, `2e3`) and
character (`'A'`, `'\n'`) literals, variables, assignment, `if`/`else`,
`while` loops, `for` loops, functions, parameters, calls and recursion. Narrow
integers are stored at their declared width but arithmetic is done at 32 bits.

### Floating point

Floating-point literals without a suffix are `f64` (`1.5`, `2e3`, `.5`).
Appending `f` or `F` makes a binary32 literal: `1.5f`, `2e3F`, `1f`.

Arithmetic follows the usual conversions:

- `f64` wins over `f32`
- `f32` wins over integer operands
- integer-only expressions stay `i32`

So `f32 + f32` uses single-precision `addss`/`fadd s`, while `f32 + f64` (or
`f32 + 1.5`) promotes to binary64. Assignment, arguments, parameters, returns
and comparisons insert the needed conversions. Conditions still convert to
`i32`, so `if (0.5f)` is false.

Both floating types are stored and passed at their declared width. `f32`
locals use 4-byte slots and `f64` locals use 8-byte slots. NaN comparisons
follow IEEE 754 (`x == x` is false when `x` is NaN), and `1.0f / 0.0f` produces
infinity.

There are no `NaN` or `Infinity` literal keywords and no casts, rounding-mode
control, or math library. As with the rest of the language, there is no full
type checker; conversions are inserted automatically.

### `while` loops

```c
i32 total = 0;
i32 i = 1;
while (i < 6) {
    total = total + i;
    i = i + 1;
}
return total;  // 15
```

The condition is enclosed in parentheses and the body is a brace-delimited
block. The condition is evaluated before each iteration.

### `for` loops

```c
i32 total = 0;
for (i32 i = 0; i < 5; i = i + 1) {
    total = total + i;
}
return total;  // 10
```

The `for` loop has the form `for (init; condition; update) { body }`. The
initializer declares the loop counter. Its type is optional:

- `for (i32 i = 0; ...)` — uses the written type
- `for (i = 0; ...)` — omits the type, defaults to `i32`

The update is typically an assignment such as `i = i + 1`.

There are no pointers, strings, casts, or unsigned types. `i8`, `i64`, and
`str` are reserved but not implemented yet.

See `types.drf` for a program that exercises the integer, character, `f32`,
and `f64` paths; it should exit with code `42`.

## Reading order

The compiler pipeline is arranged across modules in this order:

1. `drift.h`      — shared types and declarations
2. `lexer.c`      — tokens and lexer
3. `parser.c`     — AST and parser (including while/for)
4. `codegen.c`    — shared code-generation helpers
5. `x86.c`        — x86-64 generator (including while/for)
6. `arm.c`        — ARM64 generator (including while/for)
7. `toolchain.c`  — target detection, tool discovery, tool invocation
8. `config.c`     — configuration loading and precedence
9. `driver.c`     — commands, CLI, build pipeline
10. `main.c`      — entry point

## Extending the compiler

See [EXTENDING.md](EXTENDING.md) for a step-by-step guide to adding
features.
