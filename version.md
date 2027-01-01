# Drift Development Roadmap

This roadmap outlines the planned development of the Drift programming language, from its initial implementation to its first stable release.
Any features should be ticked off.

## Version 0.1.0 — Initial Implementation

Establish the foundations of the compiler and language.

- [x] Basic compiler architecture
- [x] Lexer and parser
- [x] Abstract Syntax Tree (AST)
- [x] Primitive types
- [x] Variable declarations
- [x] Constants
- [x] Functions and function calls
- [x] Basic arithmetic and logical operators
- [x] Conditional statements
- [x] Loops
- [x] Basic compiler diagnostics

## Version 0.2.0 — Language Foundations

Expand the language's type system and core functionality.

- [x] Complete primitive type system
- [x] Type checking and inference rules
- [x] Structs
- [x] Enums
- [x] Arrays
- [ ] Optional types
- [x] Pointer types
- [x] Address-of and dereference operators
- [x] String handling
- [ ] Type conversions
- [x] Scope and visibility rules

## Version 0.3.0 — Memory Management

Establish predictable and safe memory management.

- [x] Heap allocation
- [x] Stack allocation
- [x] Memory deallocation
- [x] Ownership semantics
- [x] Move semantics
- [x] Pointer lifetime rules
- [x] Memory leak diagnostics
- [x] Use-after-free diagnostics
- [x] Double-free diagnostics
- [x] Dangling pointer diagnostics
- [ ] Memory management documentation

## Version 0.4.0 — Standard Library

Establish the foundations of the Drift standard library.

- [x] Standard library architecture
- [x] Standard library import system
- [x] Input and output
- [ ] String utilities
- [ ] Mathematical functions
- [ ] Array utilities
- [ ] File operations
- [ ] Operating-system interfaces
- [ ] Error handling
- [ ] Standard library documentation

## Version 0.5.0 — Module System

Develop a complete module and compilation system.

- [x] User-defined module imports
- [x] Standard library imports
- [x] Module resolution
- [ ] Module dependency tracking
- [ ] Multiple source file compilation
- [ ] Separate compilation support
- [ ] Linking
- [ ] Module visibility rules
- [ ] Circular dependency handling
- [x] Module diagnostics

## Version 0.6.0 — Language Completeness

Complete the planned language features and improve consistency.

- [ ] Finalise language syntax
- [ ] Unsigned integer types
- [ ] Finalise operator behaviour
- [ ] Finalise type system rules
- [ ] Complete function functionality
- [ ] Complete control flow functionality
- [ ] Complete struct and enum functionality
- [ ] Complete array functionality
- [ ] Complete pointer functionality
- [ ] Consistent error handling
- [ ] Compiler diagnostic improvements
- [ ] Language reference documentation

## Version 0.7.0 — Stabilisation

Focus on reliability and implementation quality.

- [ ] Resolve known compiler bugs
- [ ] Improve compiler architecture
- [ ] Improve code generation
- [ ] Improve optimisation
- [ ] Improve runtime reliability
- [ ] Improve standard library reliability
- [ ] Expand automated testing
- [ ] Test complex programs
- [ ] Review language design inconsistencies
- [ ] Review memory management implementation

## Version 0.8.0 — Compatibility Testing

Prepare the language for a stable release.

- [ ] Establish compiler regression tests
- [ ] Establish standard library regression tests
- [ ] Establish language conformance tests
- [ ] Test cross-platform behaviour
- [ ] Test compiler consistency
- [ ] Test memory safety diagnostics
- [ ] Validate documented language behaviour
- [ ] Review public interfaces
- [ ] Identify remaining breaking design changes

## Version 0.9.0 — Release Candidate

Prepare the first stable release.

- [ ] Feature freeze
- [ ] Finalise language specification
- [ ] Finalise standard library interfaces
- [ ] Resolve critical compiler bugs
- [ ] Complete documentation
- [ ] Prepare installation instructions
- [ ] Prepare release notes
- [ ] Verify compatibility test suite
- [ ] Review release readiness

## Version 1.0.0 — First Stable Release

The first officially stable version of Drift.

- [ ] Language specification published
- [ ] Compiler release published
- [ ] Standard library released
- [ ] Installation documentation published
- [ ] Getting started documentation published
- [ ] Language reference completed
- [ ] Compatibility guarantees established
- [ ] Release notes published

---

## Post-1.0.0 Development

After `1.0.0`, Drift follows Semantic Versioning.

### Version 1.x.x — Stable Development

All minor and patch releases must maintain backwards compatibility.

- [ ] New backwards-compatible language features
- [ ] New standard library functionality
- [ ] Compiler improvements
- [ ] Performance improvements
- [ ] Bug fixes
- [ ] Documentation improvements

### Version 2.0.0 — Next Major Release

A new major release may introduce breaking changes.

- [ ] Review accumulated deprecations
- [ ] Review language design improvements
- [ ] Document breaking changes
- [ ] Provide migration guidance
- [ ] Update language specification
- [ ] Release Drift 2.0.0

---

## Development Principles

Throughout development, Drift aims to maintain the following principles:

- Predictable and consistent language behaviour.
- Explicit and understandable memory management.
- Strong compile-time diagnostics.
- Minimal unnecessary language complexity.
- A reliable and well-documented standard library.
- Long-term backwards compatibility after `1.0.0`.
