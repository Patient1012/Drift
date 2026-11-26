# Simplified MiniC compiler

A single-file version of the MiniC compiler, written to be easy to read.

The original split-up source in `../src/` is left untouched. This copy keeps
the same language and generated assembly, but uses one file and clearer names.

## Build

```sh
make
```

## Use

```sh
./minicc program.mc > program.s
cc program.s -o program
./program
```

Choose a target with `-arch`:

```sh
./minicc -arch x86_64 program.mc
./minicc -arch arm64 program.mc
```

Add `-macos` when assembling/linking on macOS (it prefixes symbols with `_`).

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
- `f64` — 64-bit IEEE double

Supported: `+ - * /`, `< > == !=`, integer, floating-point (`1.5`, `2e3`) and
character (`'A'`, `'\n'`) literals, variables, assignment, `if`/`else`,
functions, parameters, calls and recursion. Mixed integer/`f64` expressions
convert the integer operand to a double. Narrow integers are stored at their
declared width but arithmetic is done at 32 bits.

There are no loops, pointers, strings, casts, or unsigned types. `i8`, `i64`,
`f32`, and `str` are reserved but not implemented yet.

See `types.drf` for a program that exercises all four implemented types; it
should exit with code `42`.

## Reading order

The file is arranged in the same order as the compiler pipeline:

1. Tokens
2. Abstract syntax tree
3. Global state
4. Lexer
5. Parser
6. Shared code-generation helpers
7. x86-64 generator
8. ARM64 generator
9. Driver (`main`)

## Extending the compiler

See [EXTENDING.md](EXTENDING.md) for a step-by-step guide to adding
features, with worked examples for `else if`, a new operator, a `while`
loop, and new types.
