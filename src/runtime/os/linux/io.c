/*
 * io.c - Linux implementation of the Drift runtime OS write boundary.
 *
 * Uses the POSIX write(2) syscall directly. This avoids buffering in the C
 * runtime and keeps stdout/stderr behaviour deterministic under redirection,
 * pipes, and program exit (including _exit from a runtime error).
 */

#define _POSIX_C_SOURCE 200809L

#include "../os.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

static int32_t write_all(int32_t descriptor, const void *data, size_t length) {
    const uint8_t *cursor = (const uint8_t *)data;

    while (length > 0) {
        ssize_t written = write(descriptor, cursor, length);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (written == 0) {
            errno = EIO;
            return -1;
        }
        cursor += written;
        length -= (size_t)written;
    }
    return 0;
}

int32_t drift_os_write_stdout(const void *data, size_t length) {
    return write_all(STDOUT_FILENO, data, length);
}

int32_t drift_os_write_stderr(const void *data, size_t length) {
    return write_all(STDERR_FILENO, data, length);
}
