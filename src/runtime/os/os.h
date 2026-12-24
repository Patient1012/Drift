#ifndef DRIFT_RUNTIME_OS_H
#define DRIFT_RUNTIME_OS_H

/*
 * os.h - operating-system boundary for the Drift runtime.
 *
 * Each supported target OS provides `os/<os>/io.c` implementing these two
 * functions. Runtime components above this layer (io/io.c) are portable C and
 * call only this interface, so adding an OS port means supplying one file.
 *
 * Both functions write the entire byte range, retrying on EINTR and partial
 * writes, and return 0 on success or -1 on failure (with errno set where the
 * OS provides one). The OS layer never allocates or takes ownership of the
 * buffer; it borrows `const void *` for the duration of the call.
 */

#include <stddef.h>
#include <stdint.h>

/* Write `length` bytes from `data` to file descriptor 1 (stdout). */
int32_t drift_os_write_stdout(const void *data, size_t length);

/* Write `length` bytes from `data` to file descriptor 2 (stderr). */
int32_t drift_os_write_stderr(const void *data, size_t length);

#endif /* DRIFT_RUNTIME_OS_H */
