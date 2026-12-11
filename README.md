# Drift

A small, portable native compiler for the Drift language. Written in C11,
it parses Drift source, emits x86-64 or ARM64 assembly, and links it into a
native executable using your system's assembler and linker.

## Build

```bash
cd src
make
```

This produces `./drift` (and a `./minicc` copy). Requires a system assembler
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

## What Drift supports

**Types:** `i8`, `i16`, `i32`, `char`, `bool`, `f32`, `f64`

**Literals:** integers, floats (`1.5`, `2e3`, `1.5f`), characters (`'A'`),
strings (`"hi"`), booleans (`true`/`false`)

**Operators:** `+ - * /`, `< > == !=`

**Statements:** variable declaration, assignment, `return`, `if`/`else`,
`while`, `for ([type] name = init; cond; update)`, expression statements

**Functions:** parameters, return values, calls to later-declared functions,
recursion

## What Drift does not support

`i64`, unsigned types, `<=`, `>=`, `!`, `&&`, `||`, `%`, `void`,
`var`/`const`, `elif`, arrays, `switch`, globals, string operations, a
standard library, casts, multi-file compilation.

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

Runs the end-to-end Python suite (38 tests) against the real `drift` binary.

## License

GNU GPL-3.0 — see `LICENSE`.
