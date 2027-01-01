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
echo $? # bash and zsh
echo $status # fish
# 42
```

Or build and run in one step:

```bash
./drift run examples/functions.drf
echo $? # bash and zsh
echo $status # fish
# 120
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

Printing to stdout uses the optional standard library and runtime:

```drift
import("std.io");

void main() {
    io.println("Hello, world!");
    io.print("Enter something: ");
}
```

## Why Drift

### Native code, minimal opt-in runtime
Drift compiles straight to native machine code — x86-64 or ARM64 assembly,
assembled and linked with your system tools. No garbage collector, no virtual
machine. Programs that do not call stdlib functions link without any Drift
runtime objects. When a program calls `std.io`, only the required C runtime
component is compiled and linked in; see the runtime page in the Drift-Docs
repository for the current targets and ABI.

### Syntax you can read at a glance
C-inspired, deliberately small. There's no borrow checker to fight, no class
hierarchies to navigate, no hidden control flow. What you write is what runs:

```drift
i32 main() {
    i32 total = 0;
    for (i32 i = 0; i < 100; i += 1) {
        if (i % 2 == 0) {
            total += i;
            continue;
        }
        if (total > 1000) break;
    }
    return total;
}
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
754 NaN handling. No silent surprises. C-style enums
(`enum Color { RED, GREEN = 4, BLUE };`) provide file-scope integer constants
and an `enum Color` type with 32-bit integer semantics.

### Build for any target from one compiler
Generate x86-64 or ARM64 assembly for Linux, macOS, or Windows with
`--target-os` and `--target-arch`; `drift doctor` reports the detected
toolchain. Runtime components are currently implemented and verified only for
Linux x86-64; macOS and Windows runtime linking is not yet supported.

### Configure once, build everywhere
`drift.toml` plus environment variables plus command-line flags — with clear
precedence. Set your target, assembler, linker, build directory, and debug
mode per project or per invocation.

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

Runs the end-to-end Python suite (74 tests) against the real `drift` binary.

## License

GNU GPL-3.0 — see `LICENSE`. Opensource work should always be opensource.
