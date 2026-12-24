#ifndef DRIFT_RUNTIME_H
#define DRIFT_RUNTIME_H

/*
 * runtime.h - C ABI implemented by Drift runtime components.
 *
 * Runtime components are compiled as C objects and linked into Drift
 * executables. Their exported function names match the mangled names emitted
 * by the compiler for qualified standard library calls:
 *
 *     io.println(...) -> io_println(...)
 *
 * String ownership:
 *
 *   Drift string literals are static, NUL-terminated byte sequences stored in
 *   read-only data. All runtime string parameters are borrowed `const char *`:
 *   the runtime never frees or modifies them, and the caller retains ownership.
 *   There is no explicit string length in the current representation; a NUL
 *   byte terminates the string. Explicit lengths belong to a future string
 *   representation milestone.
 *
 * Error handling:
 *
 *   Drift has no exception or recoverable I/O error syntax yet. A failed
 *   stdout write terminates the process with a diagnostic on stderr and a
 *   non-zero exit status rather than silently discarding output.
 */

#include <stddef.h>
#include <stdint.h>

/* Write `text` to standard output without a trailing newline. */
void io_print(const char *text);

/* Write `text` to standard output followed by a single '\n'. */
void io_println(const char *text);

#endif /* DRIFT_RUNTIME_H */
