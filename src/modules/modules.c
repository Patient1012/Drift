/*
 * modules.c - module resolution for the Drift import system.
 *
 * Resolves imported module names to filesystem paths, distinguishing
 * standard-library modules (std. prefix) from user modules, and prevents
 * duplicate imports.
 *
 * Search strategy:
 *
 *   std.<name>   -> standard-library module
 *                   Look in stdlib_directory/<name>.drf
 *
 *   <name>       -> user module
 *                   Look relative to the source file's directory:
 *                   <source_dir>/<name>.drf
 *
 * Standard-library directory discovery:
 *
 *   1. DRIFT_STDLIB_DIR environment variable, if set.
 *   2. A "std" directory next to the compiler executable.
 *   3. A "std" directory in the current working directory.
 *
 * Interface loading:
 *
 *   Resolved imported modules are parsed for function prototypes, which are
 *   registered in imported_functions[] for code generation and runtime
 *   component discovery. Module implementations are not compiled.
 */

#include "../core/drift.h"
#include "modules.h"

#include <string.h>

/* The set of modules imported during the current compilation. */
Module imported_modules[MAX_MODULES];
int imported_module_count = 0;

/* Standard library directory. Centralised location discovery. */
char stdlib_directory[DRIFT_MAX_PATH] = "";
int stdlib_directory_set = 0;

/*
 * Copy a directory path, ensuring it ends with a path separator.
 * Returns the length of the resulting string.
 */
static int normalise_directory(char *out, size_t out_size, const char *directory) {
    size_t length;

    if (!directory || directory[0] == '\0') {
        out[0] = '\0';
        return 0;
    }

    length = strlen(directory);
    if (length >= out_size) {
        length = out_size - 1;
    }
    memcpy(out, directory, length);
    out[length] = '\0';

    if (length > 0 && out[length - 1] != platform_path_separator()[0]) {
        if (length + 1 < out_size) {
            out[length] = platform_path_separator()[0];
            out[length + 1] = '\0';
        }
    }
    return (int)strlen(out);
}

/*
 * Initialise the standard library directory from the environment, the
 * compiler's own directory, or the current working directory.
 */
void module_init_stdlib_directory(const char *compiler_path) {
    const char *env;
    char directory[DRIFT_MAX_PATH];
    char candidate[DRIFT_MAX_PATH];
    char marker[DRIFT_MAX_PATH];

    /* 1. Environment variable override. */
    env = getenv("DRIFT_STDLIB_DIR");
    if (env && env[0] != '\0') {
        normalise_directory(stdlib_directory, sizeof(stdlib_directory), env);
        stdlib_directory_set = 1;
        return;
    }

    /* 2. A std directory next to the compiler executable. */
    if (compiler_path && compiler_path[0] != '\0') {
        platform_path_dirname(compiler_path, directory, sizeof(directory));
        if (platform_path_join(candidate, sizeof(candidate),
                               directory, "std") == 0 &&
            platform_path_join(marker, sizeof(marker),
                               candidate, "io.drf") == 0 &&
            platform_file_exists(marker)) {
            normalise_directory(stdlib_directory, sizeof(stdlib_directory),
                                candidate);
            stdlib_directory_set = 1;
            return;
        }
    }

    /* 3. A std directory in the current working directory. */
    if (platform_path_join(candidate, sizeof(candidate), ".", "std") == 0 &&
        platform_path_join(marker, sizeof(marker),
                           candidate, "io.drf") == 0 &&
        platform_file_exists(marker)) {
        normalise_directory(stdlib_directory, sizeof(stdlib_directory), "std");
        stdlib_directory_set = 1;
        return;
    }
    stdlib_directory_set = 0;
}

/*
 * Register the modules named in an import statement.
 * Returns 0 on success, -1 on error (too many modules).
 * Duplicate module names are silently ignored.
 */
int module_register_import(const char *names[], int count) {
    int i;

    for (i = 0; i < count; i++) {
        /* Skip duplicates. */
        if (module_is_imported(names[i])) {
            continue;
        }

        if (imported_module_count >= MAX_MODULES) {
            return -1;
        }

		size_t nameLen = strlen(names[i]);
		if (nameLen >= sizeof(imported_modules[imported_module_count].name)) return -1;
		memcpy( imported_modules[imported_module_count].name, names[i],nameLen+1);

        imported_modules[imported_module_count].kind =
            (strncmp(names[i], "std.", 4) == 0) ? MODULE_STD : MODULE_USER;
        imported_modules[imported_module_count].resolved = 0;
        imported_modules[imported_module_count].resolved_path[0] = '\0';

        imported_module_count++;
    }
    return 0;
}

/*
 * Return 1 when the module has already been imported (duplicate check).
 */
int module_is_imported(const char *name) {
    int i;
    for (i = 0; i < imported_module_count; i++) {
        if (strcmp(imported_modules[i].name, name) == 0) return 1;
    }
    return 0;
}

/*
 * Resolve a user module name relative to the source file's directory.
 * source_dir is the directory containing the source .drf file.
 * Returns 0 on success, -1 if not found.
 */
static int resolve_user_module(const char *module_name, const char *source_dir, char *out_path, size_t out_size) {
    char candidate[DRIFT_MAX_PATH];

    /* <source_dir>/<module_name>.drf */
    if (source_dir && source_dir[0] != '\0') {
        if (platform_path_join(candidate, sizeof(candidate),
                               source_dir, module_name) == 0) {
            char with_ext[DRIFT_MAX_PATH + 8];
            snprintf(with_ext, sizeof(with_ext), "%s.drf", candidate);
            if (platform_file_exists(with_ext)) {
                snprintf(out_path, out_size, "%s", with_ext);
                return 0;
            }
        }

        /* <source_dir>/<module_name>/<module_name>.drf */
        if (platform_path_join(candidate, sizeof(candidate), source_dir, module_name) == 0) {
            char with_ext[DRIFT_MAX_PATH + 8];
            snprintf(with_ext, sizeof(with_ext), "%s/%s.drf", candidate, module_name);
            if (platform_file_exists(with_ext)) {
                snprintf(out_path, out_size, "%s", with_ext);
                return 0;
            }
        }
    }

    /* ./<module_name>.drf (current directory) */
    {
        char with_ext[DRIFT_MAX_PATH + 8];
        snprintf(with_ext, sizeof(with_ext), "%s.drf", module_name);
        if (platform_file_exists(with_ext)) {
            snprintf(out_path, out_size, "%s", with_ext);
            return 0;
        }
    }

    return -1;
}

/*
 * Resolve a standard-library module.
 * module_name is the full name including "std." prefix, e.g. "std.maths".
 * Returns 0 on success, -1 if not found.
 */
static int resolve_std_module(const char *module_name,
                              char *out_path, size_t out_size) {
    char subpath[MAX_NAME];
    char candidate[DRIFT_MAX_PATH];

    /* Strip the "std." prefix. */
    if (strncmp(module_name, "std.", 4) != 0) return -1;
    strcpy(subpath, module_name + 4);

    if (!stdlib_directory_set || stdlib_directory[0] == '\0') return -1;

    /* <stdlib_dir>/<subpath>.drf */
    if (platform_path_join(candidate, sizeof(candidate),
                           stdlib_directory, subpath) == 0) {
        char with_ext[DRIFT_MAX_PATH + 8];
        snprintf(with_ext, sizeof(with_ext), "%s.drf", candidate);
        if (platform_file_exists(with_ext)) {
            snprintf(out_path, out_size, "%s", with_ext);
            return 0;
        }
    }

    /* <stdlib_dir>/<subpath>/<last_component>.drf */
    {
        char *last_slash = strrchr(subpath, platform_path_separator()[0]);
        const char *leaf = last_slash ? last_slash + 1 : subpath;
        if (platform_path_join(candidate, sizeof(candidate),
                               stdlib_directory, subpath) == 0) {
            char with_ext[DRIFT_MAX_PATH + MAX_NAME + 8];
            snprintf(with_ext, sizeof(with_ext),
                     "%s/%s.drf", candidate, leaf);
            if (platform_file_exists(with_ext)) {
                snprintf(out_path, out_size, "%s", with_ext);
                return 0;
            }
        }
    }
    return -1;
}

/*
 * Resolve a module name to a filesystem path.
 * Returns 0 on success, -1 if the module cannot be found.
 */
int module_resolve(const char *module_name, char *out_path, size_t out_size) {
    int i;

    /* Check if already resolved. */
    for (i = 0; i < imported_module_count; i++) {
        if (strcmp(imported_modules[i].name, module_name) == 0 &&
            imported_modules[i].resolved) {
            snprintf(out_path, out_size, "%s",
                     imported_modules[i].resolved_path);
            return 0;
        }
    }

    if (strncmp(module_name, "std.", 4) == 0) {
        if (resolve_std_module(module_name, out_path, out_size) == 0) {
            /* Cache the result. */
            for (i = 0; i < imported_module_count; i++) {
                if (strcmp(imported_modules[i].name, module_name) == 0) {
                    strcpy(imported_modules[i].resolved_path, out_path);
                    imported_modules[i].resolved = 1;
                    break;
                }
            }
            return 0;
        }
    }
	else {
        /* User module - resolve relative to current directory.
         * We don't have the source directory here; it would need to be
         * passed in. For now, try the current directory. */
        if (resolve_user_module(module_name, ".", out_path, out_size) == 0) {
            for (i = 0; i < imported_module_count; i++) {
                if (strcmp(imported_modules[i].name, module_name) == 0) {
                    strcpy(imported_modules[i].resolved_path, out_path);
                    imported_modules[i].resolved = 1;
                    break;
                }
            }
            return 0;
        }
    }
    return -1;
}

/*
 * Derive the runtime component name from an imported module name.
 * std.io -> "io", std.os.files -> "os_files". User modules have no component.
 */
static void module_component_name(const Module *module, char *out, size_t out_size) {
    size_t i;

    out[0] = '\0';
    if (module->kind != MODULE_STD || strncmp(module->name, "std.", 4) != 0) {
        return;
    }
    snprintf(out, out_size, "%s", module->name + 4);
    for (i = 0; out[i] != '\0'; i++) {
        if (out[i] == '.' || out[i] == '/' || out[i] == '\\') {
            out[i] = '_';
        }
    }
}

static void register_interface(struct ASTNode *function, const Module *module) {
    ImportedFunction *entry;
    int i;

    if (imported_function_count >= MAX_IMPORTED_FUNCTIONS) {
        error_at(function->line, "too many imported function interfaces");
    }
    if (function->function.parameter_count > MAX_IMPORTED_PARAMS) {
        error_at(function->line, "too many parameters in interface '%s'",
                 function->function.name);
    }
    if (find_imported_function(function->function.name)) {
        error_at(function->line, "duplicate function interface '%s'",
                 function->function.name);
    }

    entry = &imported_functions[imported_function_count++];
    memset(entry, 0, sizeof(*entry));
    snprintf(entry->name, sizeof(entry->name), "%s", function->function.name);
    snprintf(entry->module, sizeof(entry->module), "%s", module->name);
    module_component_name(module, entry->component, sizeof(entry->component));
    entry->return_type = function->function.return_type;
    entry->parameter_count = function->function.parameter_count;
    for (i = 0; i < entry->parameter_count; i++) {
        entry->parameter_types[i] = function->function.parameter_types[i];
    }
}

/*
 * Parse and register the interfaces exported by all resolved imported
 * modules. The main source's lexer state is saved and restored around each
 * module so parsing an interface does not disturb the main compilation.
 */
int module_load_interfaces(void) {
    int i;

    imported_function_count = 0;

    for (i = 0; i < imported_module_count; i++) {
        Module *module = &imported_modules[i];
        char *module_source;
        struct ASTNode *parsed;
        const char *saved_source;
        const char *saved_path;
        LexerState saved_lexer;
        int saved_label;
        int saved_strings;
        int j;

        if (!module->resolved || module->resolved_path[0] == '\0') {
            error("module '%s' has not been resolved", module->name);
        }

        module_source = read_file(module->resolved_path);
        saved_source = source;
        saved_path = source_path;
        saved_lexer = save_lexer();
        saved_label = next_label_id;
        saved_strings = string_literal_count;

        source = module_source;
        source_path = module->resolved_path;
        source_position = 0;
        current_line = 1;
        next_label_id = 0;
        string_literal_count = 0;

        next_token();
        parsed = parse_program();

        for (j = 0; j < parsed->program.import_count; j++) {
            error_at(parsed->program.imports[j]->line,
                     "nested imports in module files are not supported");
        }
        for (j = 0; j < parsed->program.function_count; j++) {
            struct ASTNode *function = parsed->program.functions[j];
            if (function->type == NODE_FUNCTION && function->function.body == NULL) {
                register_interface(function, module);
            }
        }

        restore_lexer(saved_lexer);
        source = saved_source;
        source_path = saved_path;
        next_label_id = saved_label;
        string_literal_count = saved_strings;
        free(module_source);
    }
    return 0;
}
