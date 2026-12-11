/*
 * config.c - lightweight drift.toml and environment configuration.
 *
 * The project deliberately does not have a package manager or a full TOML
 * implementation. Drift understands a flat set of keys in optional
 * [target], [toolchain], and [build] sections.
 */

#include "drift.h"

#include <ctype.h>
#include <errno.h>
#include <string.h>

void config_init(DriftConfig *config) {
    memset(config, 0, sizeof(*config));
    config->target_os = DRIFT_OS_UNKNOWN;
    config->target_arch = TARGET_UNKNOWN;
    config->keep_intermediates = 1;
    config->debug = 0;
    snprintf(config->build_dir, sizeof(config->build_dir), "build");
}

int config_parse_bool(const char *text, int *value) {
    if (!text || !value) {
        return -1;
    }
    if (strcmp(text, "1") == 0 || strcmp(text, "true") == 0 ||
        strcmp(text, "yes") == 0 || strcmp(text, "on") == 0) {
        *value = 1;
        return 0;
    }
    if (strcmp(text, "0") == 0 || strcmp(text, "false") == 0 ||
        strcmp(text, "no") == 0 || strcmp(text, "off") == 0) {
        *value = 0;
        return 0;
    }
    return -1;
}

int config_parse_os(const char *name, DriftOS *os) {
    if (!name || !os) {
        return -1;
    }
    if (strcmp(name, "linux") == 0) {
        *os = DRIFT_OS_LINUX;
    } else if (strcmp(name, "macos") == 0 || strcmp(name, "darwin") == 0 ||
               strcmp(name, "mac") == 0) {
        *os = DRIFT_OS_MACOS;
    } else if (strcmp(name, "windows") == 0 || strcmp(name, "win32") == 0 ||
               strcmp(name, "win64") == 0) {
        *os = DRIFT_OS_WINDOWS;
    } else {
        return -1;
    }
    return 0;
}

int config_parse_arch(const char *name, Target *arch) {
    if (!name || !arch) {
        return -1;
    }
    if (strcmp(name, "x86_64") == 0 || strcmp(name, "amd64") == 0 ||
        strcmp(name, "x64") == 0) {
        *arch = TARGET_X86_64;
    } else if (strcmp(name, "arm64") == 0 || strcmp(name, "aarch64") == 0) {
        *arch = TARGET_ARM64;
    } else {
        return -1;
    }
    return 0;
}

static char *trim(char *text) {
    char *end;
    while (*text != '\0' && isspace((unsigned char)*text)) {
        text++;
    }
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) {
        end--;
        end[0] = '\0';
    }
    return text;
}

static void strip_comment(char *line) {
    int in_single = 0;
    int in_double = 0;
    char *cursor;

    for (cursor = line; *cursor != '\0'; cursor++) {
        if (*cursor == '\'' && !in_double) {
            in_single = !in_single;
        } else if (*cursor == '"' && !in_single) {
            in_double = !in_double;
        } else if (*cursor == '#' && !in_single && !in_double) {
            *cursor = '\0';
            return;
        }
    }
}

static int unquote(char *text) {
    size_t length = strlen(text);
    if (length >= 2 &&
        ((text[0] == '"' && text[length - 1] == '"') ||
         (text[0] == '\'' && text[length - 1] == '\''))) {
        memmove(text, text + 1, length - 2);
        text[length - 2] = '\0';
        return 0;
    }
    return -1;
}

static int set_value(DriftConfig *config, const char *key, const char *value,
                     char *error, size_t error_size) {
    if (strcmp(key, "target_os") == 0 || strcmp(key, "os") == 0) {
        if (config_parse_os(value, &config->target_os) != 0) {
            snprintf(error, error_size, "unknown target operating system '%s'",
                     value);
            return -1;
        }
        config->has_target_os = 1;
    } else if (strcmp(key, "target_arch") == 0 ||
               strcmp(key, "arch") == 0 ||
               strcmp(key, "architecture") == 0) {
        if (config_parse_arch(value, &config->target_arch) != 0) {
            snprintf(error, error_size, "unknown target architecture '%s'",
                     value);
            return -1;
        }
        config->has_target_arch = 1;
    } else if (strcmp(key, "assembler") == 0) {
        snprintf(config->assembler, sizeof(config->assembler), "%s", value);
        config->has_assembler = 1;
    } else if (strcmp(key, "linker") == 0) {
        snprintf(config->linker, sizeof(config->linker), "%s", value);
        config->has_linker = 1;
    } else if (strcmp(key, "build_dir") == 0 ||
               strcmp(key, "output_dir") == 0 ||
               strcmp(key, "out_dir") == 0) {
        snprintf(config->build_dir, sizeof(config->build_dir), "%s", value);
        config->has_build_dir = 1;
    } else if (strcmp(key, "output") == 0 ||
               strcmp(key, "output_name") == 0) {
        snprintf(config->output_name, sizeof(config->output_name), "%s", value);
        config->has_output_name = 1;
    } else if (strcmp(key, "keep_intermediates") == 0 ||
               strcmp(key, "keep_asm") == 0) {
        if (config_parse_bool(value, &config->keep_intermediates) != 0) {
            snprintf(error, error_size,
                     "invalid boolean value '%s' for %s", value, key);
            return -1;
        }
        config->has_keep_intermediates = 1;
    } else if (strcmp(key, "debug") == 0) {
        if (config_parse_bool(value, &config->debug) != 0) {
            snprintf(error, error_size,
                     "invalid boolean value '%s' for %s", value, key);
            return -1;
        }
        config->has_debug = 1;
    } else {
        /* Unknown keys are ignored so newer project files stay readable. */
    }
    return 0;
}

int config_load(DriftConfig *config, const char *path,
                char *error, size_t error_size) {
    FILE *file;
    char line[1024];
    int line_number = 0;

    file = fopen(path, "rb");
    if (!file) {
        if (errno == ENOENT) {
            return 1;
        }
        snprintf(error, error_size, "could not read '%s': %s",
                 path, strerror(errno));
        return -1;
    }

    while (fgets(line, sizeof(line), file)) {
        char *text;
        char *equals;
        char *key;
        char *value;

        line_number++;
        strip_comment(line);
        text = trim(line);
        if (text[0] == '\0') {
            continue;
        }
        if (text[0] == '[') {
            continue;           /* section headers are accepted and ignored */
        }
        equals = strchr(text, '=');
        if (!equals) {
            snprintf(error, error_size,
                     "%s:%d: expected 'key = value'", path, line_number);
            fclose(file);
            return -1;
        }
        *equals = '\0';
        key = trim(text);
        value = trim(equals + 1);
        (void)unquote(value);
        if (key[0] == '\0') {
            snprintf(error, error_size,
                     "%s:%d: empty configuration key", path, line_number);
            fclose(file);
            return -1;
        }
        if (set_value(config, key, value, error, error_size) != 0) {
            char detail[256];
            snprintf(detail, sizeof(detail), "%s", error);
            snprintf(error, error_size, "%s:%d: %s", path, line_number, detail);
            fclose(file);
            return -1;
        }
    }
    fclose(file);
    return 0;
}

static void apply_env_text(const char *name,
                           char *destination, size_t destination_size,
                           int *present) {
    const char *value = getenv(name);
    if (value && value[0] != '\0') {
        snprintf(destination, destination_size, "%s", value);
        if (present) {
            *present = 1;
        }
    }
}

int config_apply_environment(DriftConfig *config,
                             char *error, size_t error_size) {
    const char *value;

    value = getenv("DRIFT_TARGET_OS");
    if (value && value[0] != '\0') {
        if (config_parse_os(value, &config->target_os) != 0) {
            snprintf(error, error_size,
                     "DRIFT_TARGET_OS has unknown value '%s'", value);
            return -1;
        }
        config->has_target_os = 1;
    }

    value = getenv("DRIFT_TARGET_ARCH");
    if (value && value[0] != '\0') {
        if (config_parse_arch(value, &config->target_arch) != 0) {
            snprintf(error, error_size,
                     "DRIFT_TARGET_ARCH has unknown value '%s'", value);
            return -1;
        }
        config->has_target_arch = 1;
    }

    apply_env_text("DRIFT_ASSEMBLER", config->assembler,
                   sizeof(config->assembler), &config->has_assembler);
    apply_env_text("DRIFT_LINKER", config->linker,
                   sizeof(config->linker), &config->has_linker);
    apply_env_text("DRIFT_BUILD_DIR", config->build_dir,
                   sizeof(config->build_dir), &config->has_build_dir);
    apply_env_text("DRIFT_OUTPUT_NAME", config->output_name,
                   sizeof(config->output_name), &config->has_output_name);

    value = getenv("DRIFT_KEEP_INTERMEDIATES");
    if (value && value[0] != '\0') {
        if (config_parse_bool(value, &config->keep_intermediates) != 0) {
            snprintf(error, error_size,
                     "DRIFT_KEEP_INTERMEDIATES must be a boolean");
            return -1;
        }
        config->has_keep_intermediates = 1;
    }

    value = getenv("DRIFT_DEBUG");
    if (value && value[0] != '\0') {
        if (config_parse_bool(value, &config->debug) != 0) {
            snprintf(error, error_size, "DRIFT_DEBUG must be a boolean");
            return -1;
        }
        config->has_debug = 1;
    }
    return 0;
}
