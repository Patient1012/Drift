# Drift

A small, portable native compiler for the Drift language. Written in C11,
it parses Drift source, emits x86-64 or ARM64 assembly, and links it into a
native executable using your system's assembler and linker.

## Build

```bash
cd src
make
```

This produces `./drift`. Requires a system assembler
(`as` or `clang`) and a compiler-driver linker (`cc`, `clang`, or `gcc`).

## Quick start

```bash
./drift build examples/return42.drf -o return42
./return42
echo $?          # 42
```

Or build and run in one step:

```bash
./drift run examples/functions.drf
echo $?          # 120
```

A complete Drift program:

```drift
i32 factorial(i32 n) {
    if (n < 2) {
        return 1;
    }
    return n * factorial(n - 1);
}

i32 main() {
    return factorial(5);
}
```

## Why Drift

### Zero overhead, zero runtime
Drift compiles straight to native machine code — x86-64 or ARM64 assembly,
assembled and linked with your system tools. No garbage collector, no virtual
machine, no runtime to ship. Your program is a small, standalone executable
that starts instantly and uses exactly the memory it needs.

### Syntax you can read at a glance
C-inspired, deliberately small. There's no borrow checker to fight, no class
hierarchies to navigate, no hidden control flow. What you write is what runs:

```drift
i32 main() {
    i32 total = 0;
    for (i32 i = 0; i < 100; i = i + 1) {
        if (i % 2 == 0) {
            total = total + i;
        } else {
            continue;
        }
        if (total > 1000) break;
    }
    return total;
}
```

Braces are optional for single-statement bodies, and `else if` chains work
naturally:

```drift
if (score < 50) return "fail";
else if (score < 80) return "pass";
else return "distinction";
```

### Explicit ownership, no surprises
Drift tracks heap ownership at compile time. Move a value with `move()`,
release it with `free()`, and the compiler catches leaks, double frees, and
use-after-move before your code ever runs. `defer { }` blocks guarantee
cleanup runs when a scope exits.

### Types that match the metal
`i8`, `i16`, `i32`, `i64`, `char`, `bool`, `f32`, `f64` — widths you control,
arithmetic that behaves predictably. Narrow integers load sign- or
zero-extended; floating-point follows binary32/binary64 semantics with IEEE
754 NaN handling. No silent surprises.

### Build for any target from one compiler
Cross-compile for Linux, macOS, or Windows on x86-64 or ARM64 with
`--target-os` and `--target-arch`. Drift detects your toolchain, assembles,
links, and reports any missing pieces via `drift doctor`.

### Configure once, build everywhere
`drift.toml` plus environment variables plus command-line flags — with clear
precedence. Set your target, assembler, linker, build directory, and debug
mode per project or per invocation.

### Portable C11, dependency-free
The compiler itself is plain C11 with no external dependencies beyond a system
assembler and linker driver. Build it with `make` or CMake on any platform.
---
## CLI

```text
drift build <file>      Compile, assemble, link → executable
drift run <file>        Build and run, forwarding exit code
drift compile <file>    Emit assembly to stdout
drift emit-asm <file>   Write assembly to file
drift doctor            Report detected toolchain
drift version           Print version
drift help              Show help
```

## Tests

```bash
cd src
make test
```

Runs the end-to-end Python suite (49 tests) against the real `drift` binary.

## License

GNU GPL-3.0 — see `LICENSE`.
