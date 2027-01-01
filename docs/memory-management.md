# Memory Management (Implementation Notes)

This document describes the memory-management model implemented in the Drift compiler
(native compiler in this repository).

## Goals

- C-like low-level control with explicit heap allocation and pointers.
- Stack allocation by default for locals/parameters.
- Compile-time ownership and lifetime diagnostics (no runtime GC).
- Simple, explicit semantics (not a Rust-style borrow checker).

## Syntax (implemented)

- `T* p = &x;` — pointer to local/value (non-owning borrow).
- `*p = expr;` / `x = *p;` — pointer dereference (load/store).
- `T! name = expr;` — heap-allocated owning scalar. The compiler allocates storage with
  `malloc(sizeof(T))` and stores the initializer value.
- `free(name);` — explicit deallocation of an owning heap value (`free()`).
- `move(name);` — explicit ownership transfer.

`!` is used as a heap-allocation/ownership marker in type position, consistent with
Drift-Docs heap design notes (`T! value = ...`). Pointer `*` / address-of `&` are
implemented as a C-like low-level extension (Drift-Docs marks pointers as unspecified;
this implementation documents the chosen syntax).

## Ownership model

- **Owning heap (`T!`)**: exactly one owner. Scope exit without `free` or ownership
  transfer is a compile-time error (leak).
- **Move (`move(x)`)**: transfers ownership; source becomes moved and cannot be used.
- **Copy**: implicit copy of owning heap values is rejected. Non-owning pointers may be
  copied.
- **Borrow (`&x`)**: produces a non-owning pointer. It cannot be freed.
- **Return**: returning an owning heap variable transfers ownership to the caller.
  Returning `&local` is rejected.

## Compile-time diagnostics

The analyzer (`src/analysis.c`) reports:
- use after free
- double free
- use of moved value
- free of non-owning value
- implicit copy of heap-owned value (requires move)
- return of address of local
- heap-owned value leaking (not freed/moved before scope end)
- overwrite of owned heap value without free/move

## String literals and runtime calls

String literals are static, NUL-terminated byte sequences in read-only data.
All current runtime string parameters are borrowed `const char *` values: the
runtime never allocates, mutates, or frees them, and the caller retains
ownership. There is no explicit string length in the current representation;
a NUL byte terminates the string. Explicit lengths belong to a future string
representation milestone. See `runtime.md` for the runtime ABI.

## Limitations

- Fixed-size stack arrays (`T[N]`) are implemented for declaration, initializer
  lists, and element read/write; heap arrays are not — scalar heap allocations
  only (`T!`); heap arrays/structs not implemented.
- No full borrow/lifetime checker for aliasing; checks are direct/provable cases.
- Pointer arithmetic is parsed/codegen-limited; not fully validated.
- Analysis is intra-procedural and conservative.
- ARM64 codegen for new pointer/heap nodes is not fully implemented (x86-64 Linux path is
  the tested target).
