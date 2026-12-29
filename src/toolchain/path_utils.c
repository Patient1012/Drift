/*
 * path_utils.c - shared path helpers used by the module and runtime layers.
 */

#include "../core/drift.h"

#include <string.h>

/*
 * Copy a directory path into `out` and ensure it ends with the platform
 * path separator. Truncates to fit `out_size`, and writes an empty string
 * when `directory` is NULL or empty. Returns the resulting length.
 */
int path_normalise_directory(char *out, size_t out_size, const char *directory) {
    size_t length;

    if (!directory || directory[0] == '\0' || out_size == 0) {
        if (out_size > 0) {
            out[0] = '\0';
        }
        return 0;
    }

    length = strlen(directory);
    if (length >= out_size) {
        length = out_size - 1;
    }
    memcpy(out, directory, length);
    out[length] = '\0';

    if (length > 0 && out[length - 1] != platform_path_separator()[0] &&
        length + 1 < out_size) {
        out[length] = platform_path_separator()[0];
        out[length + 1] = '\0';
    }
    return (int)strlen(out);
}
