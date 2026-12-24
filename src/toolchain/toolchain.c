/*
 * toolchain.c - host/target detection, tool discovery, and tool invocation.
 *
 * The language frontend and code generators know nothing about assembler or
 * linker command lines. They produce assembly; this module owns the external
 * toolchain boundary.
 */

#include "../core/drift.h"

#include <ctype.h>
#include <string.h>

/* ================================================================
 * SMALL HELPERS
 * ================================================================ */

static int contains_text(const char *haystack, const char *needle) {
    return strstr(haystack, needle) != NULL;
}

static void lowercase(char *text) {
    while (*text != '\0') {
        *text = (char)tolower((unsigned char)*text);
        text++;
    }
}

static ToolKind infer_tool_kind(const char *path, int is_assembler) {
    char buffer[DRIFT_MAX_PATH];
    const char *base;

    snprintf(buffer, sizeof(buffer), "%s", path);
    base = platform_path_basename(buffer);
    lowercase(buffer);

    if (is_assembler) {
        if (strcmp(base, "as") == 0 || strstr(base, "-as") != NULL ||
            strcmp(base, "gas") == 0) {
            return TOOL_KIND_GNU_AS;
        }
    }
    if (contains_text(base, "clang") || contains_text(base, "gcc") ||
        contains_text(base, "cc")) {
        return TOOL_KIND_DRIVER;
    }
    return TOOL_KIND_UNKNOWN;
}

static void capture_version(const char *tool_path, char *out, size_t out_size) {
    const char *arguments[3];
    ProcessResult result;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    arguments[0] = tool_path;
    arguments[1] = "--version";
    arguments[2] = NULL;

    if (platform_run_capture(arguments, &result) != 0) {
        platform_free_process(&result);
        return;
    }
    if (result.data && result.length > 0) {
        const char *newline = strchr(result.data, '\n');
        size_t length = newline ? (size_t)(newline - result.data) : result.length;
        if (length >= out_size) {
            length = out_size - 1;
        }
        memcpy(out, result.data, length);
        out[length] = '\0';
    }
    platform_free_process(&result);
}

/* ================================================================
 * TARGET SELECTION
 * ================================================================ */

const char *toolchain_target_triple(const Toolchain *toolchain) {
    if (!toolchain) {
        return "";
    }
    if (toolchain->target_os == DRIFT_OS_LINUX) {
        return toolchain->target_arch == TARGET_ARM64
                   ? "aarch64-linux-gnu"
                   : "x86_64-linux-gnu";
    }
    if (toolchain->target_os == DRIFT_OS_MACOS) {
        return toolchain->target_arch == TARGET_ARM64
                   ? "arm64-apple-macos"
                   : "x86_64-apple-macos";
    }
    if (toolchain->target_os == DRIFT_OS_WINDOWS) {
        return toolchain->target_arch == TARGET_ARM64
                   ? "aarch64-pc-windows-msvc"
                   : "x86_64-pc-windows-msvc";
    }
    return "";
}

static DriftObjectFormat format_for_os(DriftOS os) {
    switch (os) {
    case DRIFT_OS_LINUX:   return DRIFT_FORMAT_ELF;
    case DRIFT_OS_MACOS:   return DRIFT_FORMAT_MACHO;
    case DRIFT_OS_WINDOWS: return DRIFT_FORMAT_COFF;
    default:               return DRIFT_FORMAT_UNKNOWN;
    }
}

/* ================================================================
 * TOOL DISCOVERY
 * ================================================================ */

static int first_available(const char *const candidates[], int count,
                           char *resolved, size_t resolved_size) {
    int index;
    for (index = 0; index < count; index++) {
        if (platform_find_executable(candidates[index],
                                     resolved, resolved_size) == 0) {
            return index;
        }
    }
    return -1;
}

static void select_assembler(Toolchain *toolchain, const DriftConfig *config) {
    const char *linux_native[] = {"as", "clang", "cc"};
    const char *cross_assembler[] = {"clang"};
    const char *darwin[] = {"clang", "cc"};
    const char *windows[] = {"clang", "gcc", "cc"};
    const char *const *candidates;
    int count;
    int index;

    if (config->has_assembler) {
        snprintf(toolchain->assembler, sizeof(toolchain->assembler), "%s",
                 config->assembler);
        toolchain->assembler_kind =
            infer_tool_kind(toolchain->assembler, 1);
        if (toolchain->assembler_kind == TOOL_KIND_UNKNOWN) {
            toolchain->assembler_kind = TOOL_KIND_DRIVER;
        }
        toolchain->assembler_found =
            platform_find_executable(toolchain->assembler,
                                     toolchain->assembler_path,
                                     sizeof(toolchain->assembler_path)) == 0;
        return;
    }

    if (toolchain->target_os == DRIFT_OS_LINUX) {
        if (toolchain->cross_compiling) {
            candidates = cross_assembler;
            count = (int)(sizeof(cross_assembler) / sizeof(cross_assembler[0]));
        } else {
            candidates = linux_native;
            count = (int)(sizeof(linux_native) / sizeof(linux_native[0]));
        }
    } else if (toolchain->target_os == DRIFT_OS_MACOS) {
        candidates = darwin;
        count = (int)(sizeof(darwin) / sizeof(darwin[0]));
    } else {
        candidates = windows;
        count = (int)(sizeof(windows) / sizeof(windows[0]));
    }

    index = first_available(candidates, count, toolchain->assembler_path,
                            sizeof(toolchain->assembler_path));
    if (index < 0) {
        snprintf(toolchain->assembler, sizeof(toolchain->assembler), "%s",
                 candidates[0]);
        toolchain->assembler_found = 0;
        toolchain->assembler_kind = TOOL_KIND_UNKNOWN;
        return;
    }
    snprintf(toolchain->assembler, sizeof(toolchain->assembler), "%s",
             candidates[index]);
    toolchain->assembler_found = 1;
    toolchain->assembler_kind =
        infer_tool_kind(toolchain->assembler_path, 1);
    if (toolchain->assembler_kind == TOOL_KIND_UNKNOWN) {
        toolchain->assembler_kind = TOOL_KIND_DRIVER;
    }
}

static void select_linker(Toolchain *toolchain, const DriftConfig *config) {
    const char *linux_native[] = {"cc", "clang", "gcc"};
    const char *cross_linker[] = {"clang"};
    const char *darwin[] = {"clang", "cc"};
    const char *windows[] = {"clang", "gcc", "cc"};
    const char *const *candidates;
    int count;
    int index;

    if (config->has_linker) {
        snprintf(toolchain->linker, sizeof(toolchain->linker), "%s",
                 config->linker);
        toolchain->linker_found =
            platform_find_executable(toolchain->linker,
                                     toolchain->linker_path,
                                     sizeof(toolchain->linker_path)) == 0;
        toolchain->linker_kind = TOOL_KIND_DRIVER;
        if (strcmp(platform_path_basename(toolchain->linker), "ld") == 0 ||
            strcmp(platform_path_basename(toolchain->linker), "ld.lld") == 0 ||
            strcmp(platform_path_basename(toolchain->linker),
                   "lld-link") == 0 ||
            strcmp(platform_path_basename(toolchain->linker), "link") == 0 ||
            strcmp(platform_path_basename(toolchain->linker), "link.exe") == 0) {
            toolchain->linker_kind = TOOL_KIND_UNKNOWN;
        }
        return;
    }

    if (toolchain->target_os == DRIFT_OS_LINUX) {
        if (toolchain->cross_compiling) {
            candidates = cross_linker;
            count = (int)(sizeof(cross_linker) / sizeof(cross_linker[0]));
        } else {
            candidates = linux_native;
            count = (int)(sizeof(linux_native) / sizeof(linux_native[0]));
        }
    } else if (toolchain->target_os == DRIFT_OS_MACOS) {
        candidates = darwin;
        count = (int)(sizeof(darwin) / sizeof(darwin[0]));
    } else {
        candidates = windows;
        count = (int)(sizeof(windows) / sizeof(windows[0]));
    }

    index = first_available(candidates, count, toolchain->linker_path,
                            sizeof(toolchain->linker_path));
    if (index < 0) {
        snprintf(toolchain->linker, sizeof(toolchain->linker), "%s",
                 candidates[0]);
        toolchain->linker_found = 0;
        toolchain->linker_kind = TOOL_KIND_UNKNOWN;
        return;
    }
    snprintf(toolchain->linker, sizeof(toolchain->linker), "%s",
             candidates[index]);
    toolchain->linker_found = 1;
    toolchain->linker_kind = TOOL_KIND_DRIVER;
}

int toolchain_resolve(Toolchain *toolchain, const DriftConfig *config,
                      char *error, size_t error_size) {
    memset(toolchain, 0, sizeof(*toolchain));
    toolchain->host_os = platform_host_os();
    toolchain->host_arch = platform_host_arch();
    toolchain->target_os =
        config->has_target_os ? config->target_os : toolchain->host_os;
    toolchain->target_arch =
        config->has_target_arch ? config->target_arch : toolchain->host_arch;

    if (toolchain->target_os == DRIFT_OS_UNKNOWN) {
        snprintf(error, error_size,
                 "host operating system is not supported (supported: linux, macos, windows)");
        return -1;
    }
    if (toolchain->target_arch == TARGET_UNKNOWN) {
        snprintf(error, error_size,
                 "host architecture is not supported (supported: x86_64, arm64)");
        return -1;
    }

    toolchain->object_format = format_for_os(toolchain->target_os);
    toolchain->cross_compiling =
        toolchain->target_os != toolchain->host_os ||
        toolchain->target_arch != toolchain->host_arch;
    toolchain->debug = config->debug;

    select_assembler(toolchain, config);
    select_linker(toolchain, config);

    if (toolchain->assembler_found) {
        capture_version(toolchain->assembler_path,
                        toolchain->assembler_version,
                        sizeof(toolchain->assembler_version));
    }
    if (toolchain->linker_found) {
        capture_version(toolchain->linker_path,
                        toolchain->linker_version,
                        sizeof(toolchain->linker_version));
    }
    return 0;
}

/* ================================================================
 * REPORTING
 * ================================================================ */

static const char *tool_kind_name(ToolKind kind) {
    switch (kind) {
    case TOOL_KIND_GNU_AS: return "GNU assembler";
    case TOOL_KIND_DRIVER: return "compiler driver";
    default:               return "not configured";
    }
}

static const char *format_name(DriftObjectFormat format) {
    switch (format) {
    case DRIFT_FORMAT_ELF:   return "ELF";
    case DRIFT_FORMAT_MACHO: return "Mach-O";
    case DRIFT_FORMAT_COFF:  return "COFF";
    default:                 return "unknown";
    }
}

static const char *syntax_name(DriftObjectFormat format) {
    switch (format) {
    case DRIFT_FORMAT_MACHO: return "Apple/GAS with Mach-O directives";
    case DRIFT_FORMAT_COFF:  return "GNU/Intel syntax with COFF directives";
    case DRIFT_FORMAT_ELF:   return "GNU/Intel syntax with ELF directives";
    default:                 return "unknown";
    }
}

void toolchain_print_selection(const Toolchain *toolchain, FILE *stream) {
    if (toolchain->assembler_found) {
        fprintf(stream, "Assembler: %s (%s)\n",
                toolchain->assembler_path,
                tool_kind_name(toolchain->assembler_kind));
    } else {
        fprintf(stream, "Assembler: not found ('%s')\n", toolchain->assembler);
    }

    if (toolchain->linker_found) {
        fprintf(stream, "Linker:    %s (%s)\n",
                toolchain->linker_path,
                toolchain->linker_kind == TOOL_KIND_DRIVER
                    ? tool_kind_name(toolchain->linker_kind)
                    : "unsupported raw linker");
    } else {
        fprintf(stream, "Linker:    not found ('%s')\n", toolchain->linker);
    }
}

void toolchain_print_report(const Toolchain *toolchain,
                            const DriftConfig *config,
                            const char *config_path,
                            char problems[][256], int problem_count,
                            FILE *stream) {
    int index;

    fprintf(stream, "Drift %s\n", DRIFT_VERSION);
    fprintf(stream, "Host OS:             %s\n",
            platform_os_name(toolchain->host_os));
    fprintf(stream, "Host architecture:   %s\n",
            platform_arch_name(toolchain->host_arch));
    fprintf(stream, "Target OS:           %s\n",
            platform_os_name(toolchain->target_os));
    fprintf(stream, "Target architecture: %s\n",
            platform_arch_name(toolchain->target_arch));
    fprintf(stream, "Object format:       %s\n",
            format_name(toolchain->object_format));
    fprintf(stream, "Assembly syntax:     %s\n",
            syntax_name(toolchain->object_format));

    if (toolchain->assembler_found) {
        fprintf(stream, "Assembler:           %s (%s)\n",
                toolchain->assembler_path,
                tool_kind_name(toolchain->assembler_kind));
        if (toolchain->assembler_version[0] != '\0') {
            fprintf(stream, "  Version:           %s\n",
                    toolchain->assembler_version);
        }
    } else {
        fprintf(stream, "Assembler:           missing ('%s')\n",
                toolchain->assembler);
    }

    if (toolchain->linker_found) {
        fprintf(stream, "Linker:              %s (%s)\n",
                toolchain->linker_path,
                toolchain->linker_kind == TOOL_KIND_DRIVER
                    ? tool_kind_name(toolchain->linker_kind)
                    : "unsupported raw linker");
        if (toolchain->linker_version[0] != '\0') {
            fprintf(stream, "  Version:           %s\n",
                    toolchain->linker_version);
        }
    } else {
        fprintf(stream, "Linker:              missing ('%s')\n",
                toolchain->linker);
    }

    fprintf(stream, "Build directory:     %s\n", config->build_dir);
    fprintf(stream, "Build mode:          %s\n",
            config->debug ? "debug" : "release");
    fprintf(stream, "Keep intermediates:  %s\n",
            config->keep_intermediates ? "yes" : "no");
    fprintf(stream, "Cross compiling:     %s\n",
            toolchain->cross_compiling ? "yes" : "no");
    fprintf(stream, "Configuration:       %s\n",
            config_path ? config_path : "(defaults and environment)");
    fprintf(stream, "Toolchain status:    %s\n",
            (toolchain->assembler_found && toolchain->linker_found &&
             toolchain->linker_kind == TOOL_KIND_DRIVER)
                ? "available"
                : "unavailable");

    if (problem_count > 0) {
        fprintf(stream, "Problems:\n");
        for (index = 0; index < problem_count; index++) {
            fprintf(stream, "  - %s\n", problems[index]);
        }
    } else {
        fprintf(stream, "Problems:            none\n");
    }
}

/* ================================================================
 * ASSEMBLER AND LINKER INVOCATION
 * ================================================================ */

int toolchain_assemble(const Toolchain *toolchain,
                       const char *assembly_path, const char *object_path,
                       ProcessResult *result,
                       char *error, size_t error_size) {
    const char *arguments[10];
    char target_flag[128];
    int count = 0;

    if (result) {
        result->data = NULL;
        result->length = 0;
        result->exit_code = -1;
        result->started = 0;
    }

    arguments[count++] = toolchain->assembler_path;

    if (toolchain->assembler_kind == TOOL_KIND_GNU_AS) {
        if (toolchain->target_arch == TARGET_X86_64) {
            arguments[count++] = "--64";
        }
        if (toolchain->debug) {
            arguments[count++] = "-g";
        }
        arguments[count++] = "-o";
        arguments[count++] = object_path;
        arguments[count++] = assembly_path;
    } else if (toolchain->assembler_kind == TOOL_KIND_DRIVER) {
        if (toolchain->cross_compiling) {
            snprintf(target_flag, sizeof(target_flag), "--target=%s",
                     toolchain_target_triple(toolchain));
            arguments[count++] = target_flag;
        }
        if (toolchain->debug) {
            arguments[count++] = "-g";
        }
        arguments[count++] = "-c";
        arguments[count++] = assembly_path;
        arguments[count++] = "-o";
        arguments[count++] = object_path;
    } else {
        snprintf(error, error_size,
                 "assembler '%s' is not a supported assembler driver",
                 toolchain->assembler);
        return -1;
    }
    arguments[count] = NULL;

    if (platform_run_capture(arguments, result) != 0) {
        snprintf(error, error_size, "could not run assembler '%s'%s%s",
                 toolchain->assembler_path,
                 (result->data && result->length) ? ": " : "",
                 (result->data && result->length) ? result->data : "");
        return -1;
    }
    return 0;
}

int toolchain_link(const Toolchain *toolchain,
                   const char *const object_paths[], int object_count,
                   const char *executable_path,
                   ProcessResult *result,
                   char *error, size_t error_size) {
    const char *arguments[MAX_RUNTIME_OBJECTS + 10];
    char target_flag[128];
    int count = 0;
    int i;

    if (result) {
        result->data = NULL;
        result->length = 0;
        result->exit_code = -1;
        result->started = 0;
    }

    if (toolchain->linker_kind != TOOL_KIND_DRIVER) {
        snprintf(error, error_size,
                 "linker '%s' is not a supported linker driver; configure a "
                 "compiler driver such as clang or cc",
                 toolchain->linker);
        return -1;
    }

    arguments[count++] = toolchain->linker_path;
    if (toolchain->cross_compiling) {
        snprintf(target_flag, sizeof(target_flag), "--target=%s",
                 toolchain_target_triple(toolchain));
        arguments[count++] = target_flag;
    }
    if (toolchain->debug) {
        arguments[count++] = "-g";
    }
    for (i = 0; i < object_count; i++) {
        arguments[count++] = object_paths[i];
    }
    arguments[count++] = "-o";
    arguments[count++] = executable_path;

    /*
     * The C runtime supplies the process entry point on every platform.
     * On Linux we also request the math library, which keeps float-heavy
     * programs linkable if the backend later needs a runtime helper.
     */
    if (toolchain->target_os == DRIFT_OS_LINUX) {
        arguments[count++] = "-lm";
    }
    arguments[count] = NULL;

    if (platform_run_capture(arguments, result) != 0) {
        snprintf(error, error_size, "could not run linker '%s'%s%s",
                 toolchain->linker_path,
                 (result->data && result->length) ? ": " : "",
                 (result->data && result->length) ? result->data : "");
        return -1;
    }
    return 0;
}
