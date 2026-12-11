# Drift

A small, portable native compiler for the Drift programming language. Written in C11,
it parses Drift source, generates x86-64 or ARM64 assembly, and drives the host
assembler and linker to produce a native executable.

## Quick start

```bash
cd src
make
./drift build examples/return42.drf -o return42
./return42
echo $?          # 42
```

Or build and run in one step:

```bash
./drift run examples/functions.drf
echo $?          # 120
```

That minimal program compiles to a real native executable:

```drift
i32 main() {
    return 42;
}
```

## What Drift supports

### Types

| Type | Size | Notes |
|------|------|-------|
| `i8` | 8-bit | Signed; sign-extended on load, truncated on store |
| `i16` | 16-bit | Signed; sign-extended on load, truncated on store |
| `i32` | 32-bit | Signed; default integer width |
| `i64` | 64-bit | Lexed but rejected ("not supported yet") |
| `char` | 8-bit | Signed C-style character |
| `bool` | 8-bit | `true` / `false` literals |
| `f32` | 32-bit | IEEE 754 binary32 |
| `f64` | 64-bit | IEEE 754 binary64 (C `double`) |
| `str` | pointer | String type and literals parse; no string operations yet |

Arithmetic is performed at 32-bit precision; narrow types (`i8`, `i16`, `char`)
are sign-extended when loaded and truncated when stored. `f32` is promoted to
`f64` when mixed with `f64` operands.

### Literals

- Integer: `5`, `-3` (unary minus is lowered to `0 - x`)
- Floating-point: `1.5`, `2e3`, `.5` (f64); `1.5f`, `2e3F` (f32)
- Character: `'A'`, `'\n'`, `'\t'`, `'\r'`, `'\0'`, `'\\'`, `'\''`, `'"'`
- String: `"hello"` (pooled in read-only data)
- Boolean: `true`, `false`

### Operators

| Operator | Supported? |
|----------|-----------|
| `+`, `-`, `*`, `/` | Yes |
| `<`, `>`, `==`, `!=` | Yes |
| `%`, `<=`, `>=`, `!`, `&&`, `||` | No |

### Statements

- `type name = expr;` — variable declaration
- `name = expr;` — assignment
- `return expr;` — return
- `if (cond) { ... } else { ... }` — conditional
- `while (cond) { ... }` — loop
- `for ([type] name = init; cond; update) { ... }` — loop (type optional, defaults to `i32`)
- `expr;` — expression statement (e.g. a function call)

The `elif` keyword is not supported; nest `if`/`else` instead.

### Functions

- Parameters with declared types
- Return values of any supported type
- Calls to functions declared later in the same file
- Recursion

No `void` return type, no nested functions, no overloading.

### Imports

`import("module");` is parsed, but the standard library modules
(`std.io`, `std.maths`, `str.str`) are placeholders with no implementations yet.

## Example programs

```drift
// Arithmetic and precedence — exit 43
i32 main() {
    i32 a = 6;
    i32 b = 7;
    return a * b + 1;
}

// While loop — exit 15
i32 main() {
    i32 total = 0;
    i32 i = 1;
    while (i < 6) {
        total = total + i;
        i = i + 1;
    }
    return total;
}

// For loop — exit 10
i32 main() {
    i32 total = 0;
    for (i32 i = 0; i < 5; i = i + 1) {
        total = total + i;
    }
    return total;
}

// Recursion — exit 120
i32 factorial(i32 n) {
    if (n < 2) {
        return 1;
    }
    return n * factorial(n - 1);
}

i32 main() {
    return factorial(5);
}

// Floating point — exit 0
f64 half(f64 x) {
    return x / 2.0;
}

i32 main() {
    f64 h = half(9.0);
    if (h != 4.5) { return 1; }
    return 0;
}

// Narrow integer wraparound (i16) — exit 0
i16 narrow() {
    i16 x = 32767;
    x = x + 1;       // wraps to -32768
    return x;
}

i32 main() {
    i16 n = narrow();
    if (n != -32768) { return 1; }
    return 0;
}
```

All examples live in `examples/` and are verified to compile and run:

| Example | Demonstrates | Exit code |
|---------|--------------|-----------|
| `return42.drf` | Minimal entry point | `42` |
| `arithmetic.drf` | Variables, arithmetic, precedence | `43` |
| `control_flow.drf` | `while`, `if`, `else` | `20` |
| `functions.drf` | Parameters, return values, recursion | `120` |
| `booleans.drf` | `bool`, comparison | `7` |
| `floats.drf` | `f64`, floating-point division | `1` |
| `types.drf` | `i8`, `i16`, `char`, `f32`, `f64` | `42` |

## CLI

```text
Usage: drift <command> [options]

Commands:
  build <file>          Compile, assemble, and link a native executable.
  compile <file>        Emit assembly to stdout (or to --output).
  emit-asm <file>       Write assembly to the build directory.
  run <file> [-- args]  Build and run, forwarding the exit code.
  clean                 Remove generated build artifacts.
  doctor                Report detected tools and configuration problems.
  version               Print the compiler version.
  help                  Show the full command reference.
```

Common options:

| Option | Meaning |
|--------|---------|
| `-o, --output <path>` | Output path (`-` means stdout for `compile`/`emit-asm`) |
| `-b, --build-dir <dir>` | Build output directory (default: `build`) |
| `--target-os <os>` | `linux`, `macos`, `windows` |
| `--target-arch <arch>` | `x86_64`, `arm64` |
| `--assembler <path>` | Explicit assembler executable |
| `--linker <path>` | Explicit linker driver executable |
| `--config <path>` | Configuration file (default: `drift.toml`) |
| `--keep-intermediates` / `--no-keep-intermediates` | Keep `.s` and object files |
| `--debug` / `--release` | Build mode |
| `-v, --verbose` | Print toolchain details |
| `-h, --help` | Show help |
| `-V, --version` | Print version |

## Build

With `make` (recommended):

```bash
cd src
make                    # produces drift (and a minicc copy)
./drift build program.drf -o program
./program
```

With CMake:

```bash
cd src
cmake -S . -B build
cmake --build build
```

The compiler requires no bundled tools — it uses the system assembler
(`as` or `clang`) and a compiler-driver linker (`cc`, `clang`, or `gcc`).
Raw linkers such as `ld` are rejected.

Run `./drift doctor` to see what was detected:

```text
Drift 0.3.0
Host OS:             linux
Host architecture:   x86_64
Target OS:           linux
Target architecture: x86_64
Object format:       ELF
Assembler:           /bin/as (GNU assembler)
Linker:              /bin/cc (compiler driver)
Toolchain status:    available
Problems:            none
```

## Configuration

Drift reads an optional `drift.toml` from the current working directory:

```toml
[build]
build_dir = "out"
keep_intermediates = false
debug = true

[target]
target_os = "linux"
target_arch = "arm64"

[toolchain]
assembler = "clang"
linker = "clang"
```

Environment variables override `drift.toml`; command-line options override both.
Precedence: defaults < `drift.toml` < environment < command line.

## Tests

End-to-end tests drive the real CLI:

```bash
cd src
make test
```

or directly:

```bash
python3 ../tests/run_tests.py --binary ./drift
```

All 38 tests pass. They cover CLI parsing, target-specific assembly, real
assembling and linking, executable generation and exit codes, paths with
spaces, configuration precedence, tool discovery, `doctor` reporting, and
error propagation.

## What Drift does not support

- `i64`, unsigned types (`ui8`–`ui64`)
- `<=`, `>=`, `!`, `&&`, `||`, `%`
- `void` functions, `var`/`const` declarations, `elif`
- Arrays, `switch`, global variables, top-level statements
- Nested functions, function overloading
- `println`, `print`, `read`, `readln`
- String operations (concat, length, etc.)
- Explicit casts, standard library implementations
- Multi-file compilation / separate compilation

Signed integer overflow wraps in native code; division or remainder by zero is
undefined behavior; floating-point division by zero produces IEEE infinity/NaN.

## Repository layout

```text
Drift/
├── README.md
├── architecture.md
├── guide.md
├── examples/          Verified Drift programs (.drf)
├── src/               C compiler source
│   ├── main.c         Program entry point
│   ├── driver.c       CLI, commands, build pipeline
│   ├── lexer.c        Source text → tokens
│   ├── parser.c       Tokens → AST
│   ├── codegen.c      Shared code-generation helpers
│   ├── x86.c          x86-64 backend
│   ├── arm.c          ARM64 backend
│   ├── toolchain.c    Tool discovery, assembler/linker invocation
│   ├── config.c       drift.toml and environment configuration
│   ├── modules.c      Module import resolution
│   ├── drift.h        Shared types and declarations
│   ├── modules.h      Module declarations
│   ├── platform_posix.c   POSIX paths and process execution
│   ├── platform_windows.c Windows paths and process execution
│   ├── CMakeLists.txt
│   ├── Makefile
│   └── std/           Standard library placeholders (io, maths, str)
├── tests/
│   └── run_tests.py   End-to-end Python test suite
└── .github/
    └── workflows/     CI (Linux, macOS, Windows MinGW)
```

## Extending the compiler

See [src/EXTENDING.md](src/EXTENDING.md) for a step-by-step guide to adding
features (new keywords, operators, types, statements, and backends).

## Version

Drift 0.3.0 — see [src/drift.h](src/drift.h) for `DRIFT_VERSION`.