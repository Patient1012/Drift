/*
 * platform_posix.c - POSIX host detection, paths, and process execution.
 *
 * This file contains the only POSIX-specific code in the toolchain. The
 * compiler and toolchain layers call the small platform API declared in
 * drift.h, so there is no shell-string construction and no platform logic in
 * the language frontend or code generators.
 */

#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
/* Darwin hides mkdtemp() unless the full C namespace is requested. */
#define _DARWIN_C_SOURCE 1
#endif

#include "../core/drift.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string.h>

/* ================================================================
 * HOST DETECTION
 * ================================================================ */

DriftOS platform_host_os(void) {
    struct utsname system_info;

    if (uname(&system_info) != 0) {
        return DRIFT_OS_UNKNOWN;
    }
    if (strcmp(system_info.sysname, "Linux") == 0) {
        return DRIFT_OS_LINUX;
    }
    if (strcmp(system_info.sysname, "Darwin") == 0) {
        return DRIFT_OS_MACOS;
    }
    return DRIFT_OS_UNKNOWN;
}

Target platform_host_arch(void) {
    struct utsname system_info;

    if (uname(&system_info) != 0) {
        return TARGET_UNKNOWN;
    }
    if (strcmp(system_info.machine, "x86_64") == 0 ||
        strcmp(system_info.machine, "amd64") == 0) {
        return TARGET_X86_64;
    }
    if (strcmp(system_info.machine, "arm64") == 0 ||
        strcmp(system_info.machine, "aarch64") == 0) {
        return TARGET_ARM64;
    }
    return TARGET_UNKNOWN;
}

const char *platform_os_name(DriftOS os) {
    switch (os) {
    case DRIFT_OS_LINUX:   return "linux";
    case DRIFT_OS_MACOS:   return "macos";
    case DRIFT_OS_WINDOWS: return "windows";
    default:               return "unknown";
    }
}

const char *platform_arch_name(Target arch) {
    switch (arch) {
    case TARGET_X86_64: return "x86_64";
    case TARGET_ARM64:  return "arm64";
    default:            return "unknown";
    }
}

const char *platform_exe_suffix(DriftOS os) {
    return os == DRIFT_OS_WINDOWS ? ".exe" : "";
}

const char *platform_object_suffix(DriftObjectFormat format) {
    return format == DRIFT_FORMAT_COFF ? ".obj" : ".o";
}

const char *platform_path_separator(void) {
    return "/";
}

/* ================================================================
 * PATHS
 * ================================================================ */

int platform_file_exists(const char *path) {
    struct stat status;
    return path && stat(path, &status) == 0;
}

int64_t platform_file_mtime(const char *path) {
    struct stat status;
    if (!path || stat(path, &status) != 0) {
        return -1;
    }
#if defined(__APPLE__)
    return (int64_t)status.st_mtimespec.tv_sec * INT64_C(1000000000) +
           (int64_t)status.st_mtimespec.tv_nsec;
#else
    return (int64_t)status.st_mtim.tv_sec * INT64_C(1000000000) +
           (int64_t)status.st_mtim.tv_nsec;
#endif
}

int platform_is_executable(const char *path) {
    struct stat status;
    if (!path || stat(path, &status) != 0) {
        return 0;
    }
    return S_ISREG(status.st_mode) && access(path, X_OK) == 0;
}

int platform_path_is_absolute(const char *path) {
    return path && path[0] == '/';
}

const char *platform_path_basename(const char *path) {
    const char *slash;

    if (!path) {
        return "";
    }
    slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

void platform_path_dirname(const char *path, char *out, size_t out_size) {
    const char *slash;
    size_t length;

    if (!path || out_size == 0) {
        return;
    }
    slash = strrchr(path, '/');
    if (!slash) {
        snprintf(out, out_size, ".");
        return;
    }
    length = (size_t)(slash - path);
    if (length == 0) {
        length = 1;             /* keep the root slash */
    }
    if (length >= out_size) {
        length = out_size - 1;
    }
    memcpy(out, path, length);
    out[length] = '\0';
}

void platform_path_stem(const char *path, char *out, size_t out_size) {
    const char *base = platform_path_basename(path);
    const char *dot = strrchr(base, '.');

    if (!out || out_size == 0) {
        return;
    }
    if (dot && dot != base) {
        size_t length = (size_t)(dot - base);
        if (length >= out_size) {
            length = out_size - 1;
        }
        memcpy(out, base, length);
        out[length] = '\0';
    } else {
        snprintf(out, out_size, "%s", base);
    }
}

int platform_path_join(char *out, size_t out_size,
                       const char *directory, const char *name) {
    size_t length;

    if (!out || out_size == 0) {
        return -1;
    }
    if (!directory || directory[0] == '\0') {
        snprintf(out, out_size, "%s", name ? name : "");
        return 0;
    }
    if (!name || name[0] == '\0') {
        snprintf(out, out_size, "%s", directory);
        return 0;
    }
    if (platform_path_is_absolute(name)) {
        snprintf(out, out_size, "%s", name);
        return 0;
    }

    length = strlen(directory);
    if (directory[length - 1] == '/') {
        snprintf(out, out_size, "%s%s", directory, name);
    } else {
        snprintf(out, out_size, "%s/%s", directory, name);
    }
    return 0;
}

int platform_mkdir_p(const char *path) {
    char buffer[DRIFT_MAX_PATH];
    size_t length;
    size_t i;

    if (!path || path[0] == '\0') {
        return 0;
    }
    if (strlen(path) >= sizeof(buffer)) {
        return -1;
    }
    snprintf(buffer, sizeof(buffer), "%s", path);
    length = strlen(buffer);

    /* Trim trailing slashes, but preserve the root. */
    while (length > 1 && buffer[length - 1] == '/') {
        buffer[--length] = '\0';
    }

    for (i = 1; i < length; i++) {
        if (buffer[i] == '/') {
            buffer[i] = '\0';
            if (buffer[0] != '\0' && mkdir(buffer, 0777) != 0 &&
                errno != EEXIST) {
                return -1;
            }
            buffer[i] = '/';
        }
    }
    if (mkdir(buffer, 0777) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

int platform_remove_tree(const char *path) {
    struct stat status;
    DIR *directory;
    struct dirent *entry;

    if (!path || path[0] == '\0') {
        return 0;
    }
    if (lstat(path, &status) != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!S_ISDIR(status.st_mode)) {
        return unlink(path);
    }

    directory = opendir(path);
    if (!directory) {
        return -1;
    }
    while ((entry = readdir(directory)) != NULL) {
        char child[DRIFT_MAX_PATH];
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (platform_path_join(child, sizeof(child), path, entry->d_name) != 0) {
            closedir(directory);
            return -1;
        }
        if (platform_remove_tree(child) != 0) {
            closedir(directory);
            return -1;
        }
    }
    closedir(directory);
    return rmdir(path);
}

int platform_make_temp_dir(char *out, size_t out_size, const char *prefix) {
    const char *base = getenv("TMPDIR");
    char template_path[DRIFT_MAX_PATH];

    if (!base || base[0] == '\0') {
        base = "/tmp";
    }
    if (snprintf(template_path, sizeof(template_path), "%s/drift-%s-XXXXXX",
                 base, prefix ? prefix : "tmp") >=
        (int)sizeof(template_path)) {
        return -1;
    }
    if (!mkdtemp(template_path)) {
        return -1;
    }
    snprintf(out, out_size, "%s", template_path);
    return 0;
}

/* ================================================================
 * EXECUTABLE LOOKUP
 * ================================================================ */

static int has_path_separator(const char *name) {
    return strchr(name, '/') != NULL;
}

int platform_find_executable(const char *name, char *out, size_t out_size) {
    const char *path_value;
    const char *cursor;

    if (!name || name[0] == '\0') {
        return -1;
    }
    if (has_path_separator(name)) {
        if (platform_is_executable(name)) {
            snprintf(out, out_size, "%s", name);
            return 0;
        }
        return -1;
    }

    path_value = getenv("PATH");
    if (!path_value) {
        path_value = "/usr/local/bin:/usr/bin:/bin";
    }

    cursor = path_value;
    while (*cursor != '\0') {
        const char *end = strchr(cursor, ':');
        size_t directory_length = end ? (size_t)(end - cursor) : strlen(cursor);
        char directory[DRIFT_MAX_PATH];
        char candidate[DRIFT_MAX_PATH];

        if (directory_length == 0) {
            snprintf(directory, sizeof(directory), ".");
        } else if (directory_length >= sizeof(directory)) {
            directory_length = sizeof(directory) - 1;
            memcpy(directory, cursor, directory_length);
            directory[directory_length] = '\0';
        } else {
            memcpy(directory, cursor, directory_length);
            directory[directory_length] = '\0';
        }

        if (platform_path_join(candidate, sizeof(candidate),
                               directory, name) == 0 &&
            platform_is_executable(candidate)) {
            snprintf(out, out_size, "%s", candidate);
            return 0;
        }
        if (!end) {
            break;
        }
        cursor = end + 1;
    }
    return -1;
}

/* ================================================================
 * PROCESS EXECUTION
 * ================================================================ */

static void set_process_message(ProcessResult *result, const char *message) {
    size_t length = strlen(message);
    free(result->data);
    result->data = (char *)malloc(length + 1);
    if (result->data) {
        memcpy(result->data, message, length + 1);
        result->length = length;
    }
}

static int append_bytes(ProcessResult *result, const char *bytes, size_t count) {
    char *grown;
    size_t required = result->length + count + 1;

    grown = (char *)realloc(result->data, required);
    if (!grown) {
        return -1;
    }
    result->data = grown;
    memcpy(result->data + result->length, bytes, count);
    result->length += count;
    result->data[result->length] = '\0';
    return 0;
}

int platform_run_capture(const char *const argv[], ProcessResult *result) {
    int pipe_descriptors[2];
    pid_t child;
    int wait_status;
    char buffer[4096];

    if (!result) {
        return -1;
    }
    memset(result, 0, sizeof(*result));
    result->exit_code = -1;

    if (pipe(pipe_descriptors) != 0) {
        set_process_message(result, "could not create a process pipe");
        return -1;
    }

    child = fork();
    if (child < 0) {
        close(pipe_descriptors[0]);
        close(pipe_descriptors[1]);
        set_process_message(result, "could not start the external process");
        return -1;
    }

    if (child == 0) {
        char message[512];
        int written;

        close(pipe_descriptors[0]);
        if (dup2(pipe_descriptors[1], STDOUT_FILENO) < 0 ||
            dup2(pipe_descriptors[1], STDERR_FILENO) < 0) {
            _exit(127);
        }
        close(pipe_descriptors[1]);
        execvp(argv[0], (char *const *)argv);

        written = snprintf(message, sizeof(message),
                           "drift: could not execute '%s': %s\n",
                           argv[0], strerror(errno));
        if (written > 0) {
            (void)write(STDERR_FILENO, message, (size_t)written);
        }
        _exit(127);
    }

    close(pipe_descriptors[1]);
    result->started = 1;
    result->data = (char *)malloc(1);
    if (result->data) {
        result->data[0] = '\0';
    }

    for (;;) {
        ssize_t count = read(pipe_descriptors[0], buffer, sizeof(buffer));
        if (count > 0) {
            if (append_bytes(result, buffer, (size_t)count) != 0) {
                break;
            }
        } else if (count == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    close(pipe_descriptors[0]);

    for (;;) {
        if (waitpid(child, &wait_status, 0) >= 0) {
            break;
        }
        if (errno != EINTR) {
            return -1;
        }
    }

    if (WIFEXITED(wait_status)) {
        result->exit_code = WEXITSTATUS(wait_status);
    } else if (WIFSIGNALED(wait_status)) {
        result->exit_code = 128 + WTERMSIG(wait_status);
    }
    return 0;
}

int platform_run_inherit(const char *const argv[], int *exit_code,
                         char *error, size_t error_size) {
    int status_pipe[2];
    pid_t child;
    int wait_status;
    char exec_error[512];
    ssize_t exec_error_length = 0;

    if (pipe(status_pipe) != 0) {
        snprintf(error, error_size, "could not create a process pipe");
        return -1;
    }
    if (fcntl(status_pipe[1], F_SETFD, FD_CLOEXEC) != 0) {
        close(status_pipe[0]);
        close(status_pipe[1]);
        snprintf(error, error_size, "could not configure a process pipe");
        return -1;
    }

    child = fork();
    if (child < 0) {
        close(status_pipe[0]);
        close(status_pipe[1]);
        snprintf(error, error_size, "could not start the executable");
        return -1;
    }

    if (child == 0) {
        int saved_errno;
        close(status_pipe[0]);
        execvp(argv[0], (char *const *)argv);
        saved_errno = errno;
        (void)write(status_pipe[1], &saved_errno, sizeof(saved_errno));
        _exit(127);
    }

    close(status_pipe[1]);
    exec_error_length = read(status_pipe[0], exec_error, sizeof(exec_error));
    close(status_pipe[0]);

    for (;;) {
        if (waitpid(child, &wait_status, 0) >= 0) {
            break;
        }
        if (errno != EINTR) {
            snprintf(error, error_size, "could not wait for the executable");
            return -1;
        }
    }

    if (exec_error_length == (ssize_t)sizeof(int)) {
        int saved_errno;
        memcpy(&saved_errno, exec_error, sizeof(saved_errno));
        snprintf(error, error_size, "could not execute '%s': %s",
                 argv[0], strerror(saved_errno));
        return -1;
    }

    if (WIFEXITED(wait_status)) {
        *exit_code = WEXITSTATUS(wait_status);
    } else if (WIFSIGNALED(wait_status)) {
        *exit_code = 128 + WTERMSIG(wait_status);
    } else {
        *exit_code = 1;
    }
    return 0;
}

void platform_free_process(ProcessResult *result) {
    if (!result) {
        return;
    }
    free(result->data);
    result->data = NULL;
    result->length = 0;
}
