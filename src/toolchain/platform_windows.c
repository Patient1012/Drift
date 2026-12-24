/*
 * platform_windows.c - Windows host detection, paths, and process execution.
 *
 * All Windows-specific code lives here. Processes are started with
 * CreateProcessA and an explicitly quoted argument vector; Drift never builds
 * a shell command string.
 */

#include "../core/drift.h"

#include <windows.h>
#include <direct.h>
#include <errno.h>
#include <io.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <string.h>

#ifndef DRIFT_MAX_COMMAND_LINE
#define DRIFT_MAX_COMMAND_LINE 32767
#endif

/* ================================================================
 * HOST DETECTION
 * ================================================================ */

DriftOS platform_host_os(void) {
    return DRIFT_OS_WINDOWS;
}

Target platform_host_arch(void) {
#if defined(_M_ARM64) || defined(__aarch64__)
    return TARGET_ARM64;
#elif defined(_M_X64) || defined(__x86_64__) || defined(_M_AMD64)
    return TARGET_X86_64;
#else
    return TARGET_UNKNOWN;
#endif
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
    return "\\";
}

/* ================================================================
 * PATHS
 * ================================================================ */

static int is_separator(char character) {
    return character == '/' || character == '\\';
}

static int has_path_separator(const char *name) {
    return strchr(name, '/') != NULL || strchr(name, '\\') != NULL;
}

int platform_file_exists(const char *path) {
    DWORD attributes;
    if (!path || path[0] == '\0') {
        return 0;
    }
    attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES;
}

int64_t platform_file_mtime(const char *path) {
    struct _stat status;
    if (!path || _stat(path, &status) != 0) {
        return -1;
    }
    return (int64_t)status.st_mtime * INT64_C(1000000000);
}

int platform_is_executable(const char *path) {
    DWORD attributes;
    if (!path || path[0] == '\0') {
        return 0;
    }
    attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

int platform_path_is_absolute(const char *path) {
    if (!path || path[0] == '\0') {
        return 0;
    }
    if (is_separator(path[0])) {
        return 1;
    }
    return path[0] != '\0' && path[1] == ':';
}

const char *platform_path_basename(const char *path) {
    const char *last = NULL;
    const char *cursor;

    if (!path) {
        return "";
    }
    for (cursor = path; *cursor != '\0'; cursor++) {
        if (is_separator(*cursor)) {
            last = cursor;
        }
    }
    return last ? last + 1 : path;
}

void platform_path_dirname(const char *path, char *out, size_t out_size) {
    const char *last = NULL;
    const char *cursor;
    size_t length;

    if (!path || out_size == 0) {
        return;
    }
    for (cursor = path; *cursor != '\0'; cursor++) {
        if (is_separator(*cursor)) {
            last = cursor;
        }
    }
    if (!last) {
        snprintf(out, out_size, ".");
        return;
    }
    length = (size_t)(last - path);
    if (length == 0) {
        length = 1;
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
    if (is_separator(directory[length - 1])) {
        snprintf(out, out_size, "%s%s", directory, name);
    } else {
        snprintf(out, out_size, "%s\\%s", directory, name);
    }
    return 0;
}

int platform_mkdir_p(const char *path) {
    char buffer[DRIFT_MAX_PATH];
    size_t length;
    size_t i;
    size_t start = 0;

    if (!path || path[0] == '\0') {
        return 0;
    }
    if (strlen(path) >= sizeof(buffer)) {
        return -1;
    }
    snprintf(buffer, sizeof(buffer), "%s", path);
    length = strlen(buffer);

    while (length > 1 && is_separator(buffer[length - 1])) {
        buffer[--length] = '\0';
    }

    if (length >= 2 && buffer[1] == ':') {
        start = 2;
    }
    for (i = start + 1; i < length; i++) {
        if (is_separator(buffer[i])) {
            char saved = buffer[i];
            buffer[i] = '\0';
            if (buffer[0] != '\0' && _mkdir(buffer) != 0 && errno != EEXIST) {
                return -1;
            }
            buffer[i] = saved;
        }
    }
    if (_mkdir(buffer) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

int platform_remove_tree(const char *path) {
    DWORD attributes;
    WIN32_FIND_DATAA entry;
    HANDLE search;
    char pattern[DRIFT_MAX_PATH];

    if (!path || path[0] == '\0') {
        return 0;
    }
    attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return 0;
    }
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return DeleteFileA(path) ? 0 : -1;
    }

    if (snprintf(pattern, sizeof(pattern), "%s\\*", path) >=
        (int)sizeof(pattern)) {
        return -1;
    }
    search = FindFirstFileA(pattern, &entry);
    if (search == INVALID_HANDLE_VALUE) {
        return RemoveDirectoryA(path) ? 0 : -1;
    }
    do {
        char child[DRIFT_MAX_PATH];
        if (strcmp(entry.cFileName, ".") == 0 ||
            strcmp(entry.cFileName, "..") == 0) {
            continue;
        }
        if (platform_path_join(child, sizeof(child), path, entry.cFileName) != 0) {
            FindClose(search);
            return -1;
        }
        if (platform_remove_tree(child) != 0) {
            FindClose(search);
            return -1;
        }
    } while (FindNextFileA(search, &entry));
    FindClose(search);
    return RemoveDirectoryA(path) ? 0 : -1;
}

int platform_make_temp_dir(char *out, size_t out_size, const char *prefix) {
    char base[MAX_PATH];
    DWORD base_length;
    unsigned int attempt;

    base_length = GetTempPathA((DWORD)sizeof(base), base);
    if (base_length == 0 || base_length >= sizeof(base)) {
        snprintf(base, sizeof(base), ".");
    }

    for (attempt = 0; attempt < 100; attempt++) {
        snprintf(out, out_size, "%sdrift-%s-%lu-%u",
                 base, prefix ? prefix : "tmp",
                 (unsigned long)GetCurrentProcessId(), attempt);
        if (CreateDirectoryA(out, NULL)) {
            return 0;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            return -1;
        }
    }
    return -1;
}

/* ================================================================
 * EXECUTABLE LOOKUP
 * ================================================================ */

static int executable_with_suffix(const char *path, char *out, size_t out_size) {
    if (platform_is_executable(path)) {
        snprintf(out, out_size, "%s", path);
        return 0;
    }
    if (strchr(platform_path_basename(path), '.') == NULL) {
        char with_extension[DRIFT_MAX_PATH];
        snprintf(with_extension, sizeof(with_extension), "%s.exe", path);
        if (platform_is_executable(with_extension)) {
            snprintf(out, out_size, "%s", with_extension);
            return 0;
        }
    }
    return -1;
}

int platform_find_executable(const char *name, char *out, size_t out_size) {
    const char *path_value;
    const char *cursor;

    if (!name || name[0] == '\0') {
        return -1;
    }
    if (has_path_separator(name)) {
        return executable_with_suffix(name, out, out_size);
    }

    path_value = getenv("PATH");
    if (!path_value) {
        path_value = ".";
    }

    cursor = path_value;
    while (*cursor != '\0') {
        const char *end = strchr(cursor, ';');
        size_t directory_length = end ? (size_t)(end - cursor) : strlen(cursor);
        char directory[DRIFT_MAX_PATH];
        char candidate[DRIFT_MAX_PATH];

        if (directory_length == 0) {
            snprintf(directory, sizeof(directory), ".");
        } else {
            if (directory_length >= sizeof(directory)) {
                directory_length = sizeof(directory) - 1;
            }
            memcpy(directory, cursor, directory_length);
            directory[directory_length] = '\0';
        }

        if (platform_path_join(candidate, sizeof(candidate),
                               directory, name) == 0 &&
            executable_with_suffix(candidate, out, out_size) == 0) {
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
 * COMMAND-LINE QUOTING
 * ================================================================ */

static int append_buffer(char **buffer, size_t *length, size_t *capacity,
                         const char *text, size_t count) {
    char *grown;
    size_t required = *length + count + 1;

    if (required > DRIFT_MAX_COMMAND_LINE) {
        return -1;
    }
    if (required > *capacity) {
        size_t new_capacity = *capacity ? *capacity : 256;
        while (new_capacity < required) {
            new_capacity *= 2;
        }
        grown = (char *)realloc(*buffer, new_capacity);
        if (!grown) {
            return -1;
        }
        *buffer = grown;
        *capacity = new_capacity;
    }
    memcpy(*buffer + *length, text, count);
    *length += count;
    (*buffer)[*length] = '\0';
    return 0;
}

static int append_quoted_argument(char **buffer, size_t *length,
                                  size_t *capacity, const char *argument) {
    const char *cursor;
    size_t backslashes = 0;
    int needs_quotes = argument[0] == '\0' ||
                       strpbrk(argument, " \t\n\v\"") != NULL;

    if (!needs_quotes) {
        return append_buffer(buffer, length, capacity,
                             argument, strlen(argument));
    }
    if (append_buffer(buffer, length, capacity, "\"", 1) != 0) {
        return -1;
    }
    for (cursor = argument; *cursor != '\0'; cursor++) {
        if (*cursor == '\\') {
            backslashes++;
        } else if (*cursor == '"') {
            size_t i;
            for (i = 0; i < backslashes * 2 + 1; i++) {
                if (append_buffer(buffer, length, capacity, "\\", 1) != 0) {
                    return -1;
                }
            }
            if (append_buffer(buffer, length, capacity, "\"", 1) != 0) {
                return -1;
            }
            backslashes = 0;
        } else {
            size_t i;
            for (i = 0; i < backslashes; i++) {
                if (append_buffer(buffer, length, capacity, "\\", 1) != 0) {
                    return -1;
                }
            }
            backslashes = 0;
            if (append_buffer(buffer, length, capacity, cursor, 1) != 0) {
                return -1;
            }
        }
    }
    for (; backslashes > 0; backslashes--) {
        if (append_buffer(buffer, length, capacity, "\\\\", 2) != 0) {
            return -1;
        }
    }
    return append_buffer(buffer, length, capacity, "\"", 1);
}

static char *build_command_line(const char *const argv[]) {
    char *line = NULL;
    size_t length = 0;
    size_t capacity = 0;
    int index;

    for (index = 0; argv[index] != NULL; index++) {
        if (index > 0) {
            if (append_buffer(&line, &length, &capacity, " ", 1) != 0) {
                free(line);
                return NULL;
            }
        }
        if (append_quoted_argument(&line, &length, &capacity,
                                   argv[index]) != 0) {
            free(line);
            return NULL;
        }
    }
    if (!line) {
        line = (char *)malloc(1);
        if (line) {
            line[0] = '\0';
        }
    }
    return line;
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
    SECURITY_ATTRIBUTES attributes;
    STARTUPINFOA startup;
    PROCESS_INFORMATION process;
    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;
    char *command_line;
    char buffer[4096];
    DWORD exit_status = 1;
    int ok = 0;

    if (!result) {
        return -1;
    }
    memset(result, 0, sizeof(*result));
    result->exit_code = -1;

    command_line = build_command_line(argv);
    if (!command_line) {
        set_process_message(result, "could not build the process command line");
        return -1;
    }

    memset(&attributes, 0, sizeof(attributes));
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;

    if (!CreatePipe(&read_pipe, &write_pipe, &attributes, 0)) {
        free(command_line);
        set_process_message(result, "could not create a process pipe");
        return -1;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = write_pipe;
    startup.hStdError = write_pipe;

    memset(&process, 0, sizeof(process));
    if (!CreateProcessA(NULL, command_line, NULL, NULL, TRUE, 0, NULL, NULL,
                        &startup, &process)) {
        char message[256];
        snprintf(message, sizeof(message),
                 "could not start process (Windows error %lu)",
                 (unsigned long)GetLastError());
        free(command_line);
        CloseHandle(read_pipe);
        CloseHandle(write_pipe);
        set_process_message(result, message);
        return -1;
    }

    free(command_line);
    CloseHandle(write_pipe);
    result->started = 1;
    result->data = (char *)malloc(1);
    if (result->data) {
        result->data[0] = '\0';
    }

    for (;;) {
        DWORD count = 0;
        if (!ReadFile(read_pipe, buffer, sizeof(buffer), &count, NULL)) {
            break;
        }
        if (count == 0) {
            break;
        }
        if (append_bytes(result, buffer, count) != 0) {
            break;
        }
    }
    CloseHandle(read_pipe);

    WaitForSingleObject(process.hProcess, INFINITE);
    if (GetExitCodeProcess(process.hProcess, &exit_status)) {
        result->exit_code = (int)exit_status;
        ok = 1;
    }
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    return ok ? 0 : -1;
}

int platform_run_inherit(const char *const argv[], int *exit_code,
                         char *error, size_t error_size) {
    STARTUPINFOA startup;
    PROCESS_INFORMATION process;
    char *command_line;
    DWORD exit_status = 1;

    command_line = build_command_line(argv);
    if (!command_line) {
        snprintf(error, error_size, "could not build the process command line");
        return -1;
    }

    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    memset(&process, 0, sizeof(process));

    if (!CreateProcessA(NULL, command_line, NULL, NULL, TRUE, 0, NULL, NULL,
                        &startup, &process)) {
        snprintf(error, error_size,
                 "could not execute '%s' (Windows error %lu)",
                 argv[0], (unsigned long)GetLastError());
        free(command_line);
        return -1;
    }
    free(command_line);

    WaitForSingleObject(process.hProcess, INFINITE);
    if (!GetExitCodeProcess(process.hProcess, &exit_status)) {
        snprintf(error, error_size, "could not read the process exit code");
        CloseHandle(process.hProcess);
        CloseHandle(process.hThread);
        return -1;
    }
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    *exit_code = (int)exit_status;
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
