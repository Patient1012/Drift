/*
 * io.c - Drift std.io runtime component.
 *
 * Implements the C ABI declared in runtime.h for the `io` component:
 *
 *     io.print    -> io_print
 *     io.println  -> io_println
 *
 * Strings are borrowed, NUL-terminated const char * values owned by the
 * caller. This file never allocates, mutates, or frees its arguments.
 */

#include "../os/os.h"
#include "../runtime.h"

#include <stdlib.h>
#include <string.h>

static void io_fail(const char *message) {
    static const char prefix[] = "drift runtime error: ";
    (void)drift_os_write_stderr(prefix, sizeof(prefix) - 1);
    (void)drift_os_write_stderr(message, strlen(message));
    (void)drift_os_write_stderr("\n", 1);
    exit(1);
}

void io_print(const char *text) {
    if (!text) {
        io_fail("io.print: null string");
    }
    if (drift_os_write_stdout(text, strlen(text)) != 0) {
        io_fail("io.print: stdout write failed");
    }
}

void io_println(const char *text) {
    if (!text) {
        io_fail("io.println: null string");
    }
    if (drift_os_write_stdout(text, strlen(text)) != 0 ||
        drift_os_write_stdout("\n", 1) != 0) {
        io_fail("io.println: stdout write failed");
    }
}
