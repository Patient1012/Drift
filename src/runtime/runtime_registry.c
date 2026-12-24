/*
 * runtime_registry.c - runtime component discovery, selection, and compilation.
 *
 * Layering:
 *
 *   driver.c -> runtime_registry.c -> toolchain C driver -> C sources in
 *   runtime/io/io.c and runtime/os/<os>/io.c
 *
 * Runtime components are data, not hardcoded per function in codegen: each
 * entry names its C sources and the mangled symbols it provides. AST call
 * collection decides which components are actually needed, and only those
 * components are compiled and linked.
 *
 * Object files are cached under <build_dir>/runtime/<target-triple>/ and
 * rebuilt whenever a runtime source or header is newer than the object.
 */

#include "runtime_registry.h"
#include "../modules/modules.h"

#include <string.h>

#define MAX_COMPONENT_SOURCES 4
#define MAX_COMPONENT_SYMBOLS 8
#define MAX_REFERENCED_SYMBOLS 128
#define RUNTIME_DEPENDENCY_COUNT (MAX_COMPONENT_SOURCES * MAX_RUNTIME_OBJECTS + 4)

typedef struct {
    const char *name;
    const char *sources[MAX_COMPONENT_SOURCES];
    int source_count;
    const char *symbols[MAX_COMPONENT_SYMBOLS];
    int symbol_count;
} RuntimeComponent;

/*
 * The component table. Source paths are relative to runtime_directory.
 * "%s" in a source path is replaced by the selected OS name (linux/macos/
 * windows). Symbol names are the mangled C names exported by the component.
 */
static const RuntimeComponent runtime_components[] = {
    {
        "io",
        { "io/io.c", "os/%s/io.c" },
        2,
        { "io_print", "io_println" },
        2
    }
};
static const int runtime_component_count =
    (int)(sizeof(runtime_components) / sizeof(runtime_components[0]));

/* Directory containing runtime.h, io/, and os/. */
char runtime_directory[DRIFT_MAX_PATH] = "";
int runtime_directory_set = 0;

static void normalise_directory(char *out, size_t out_size,
                                const char *directory) {
    size_t length;

    if (!directory || directory[0] == '\0') {
        out[0] = '\0';
        return;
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
}

/*
 * Discover the runtime directory in priority order:
 *   1. DRIFT_RUNTIME_DIR
 *   2. <compiler_dir>/runtime (identified by runtime.h)
 *   3. ./runtime (identified by runtime.h)
 */
void runtime_init_directory(const char *compiler_path) {
    const char *env;
    char directory[DRIFT_MAX_PATH];
    char candidate[DRIFT_MAX_PATH];
    char marker[DRIFT_MAX_PATH];

    env = getenv("DRIFT_RUNTIME_DIR");
    if (env && env[0] != '\0') {
        normalise_directory(runtime_directory, sizeof(runtime_directory), env);
        runtime_directory_set = 1;
        return;
    }

    if (compiler_path && compiler_path[0] != '\0') {
        platform_path_dirname(compiler_path, directory, sizeof(directory));
        if (platform_path_join(candidate, sizeof(candidate),
                               directory, "runtime") == 0 &&
            platform_path_join(marker, sizeof(marker),
                               candidate, "runtime.h") == 0 &&
            platform_file_exists(marker)) {
            normalise_directory(runtime_directory, sizeof(runtime_directory),
                                candidate);
            runtime_directory_set = 1;
            return;
        }
    }

    if (platform_path_join(candidate, sizeof(candidate), ".", "runtime") == 0 &&
        platform_path_join(marker, sizeof(marker),
                           candidate, "runtime.h") == 0 &&
        platform_file_exists(marker)) {
        normalise_directory(runtime_directory, sizeof(runtime_directory),
                            "runtime");
        runtime_directory_set = 1;
        return;
    }

    runtime_directory[0] = '\0';
    runtime_directory_set = 0;
}

/* ================================================================
 * REFERENCED SYMBOL COLLECTION
 * ================================================================ */

typedef struct {
    char names[MAX_REFERENCED_SYMBOLS][MAX_NAME * 2];
    int count;
} SymbolSet;

static void symbol_set_add(SymbolSet *set, const char *name) {
    int i;
    for (i = 0; i < set->count; i++) {
        if (strcmp(set->names[i], name) == 0) {
            return;
        }
    }
    if (set->count >= MAX_REFERENCED_SYMBOLS) {
        return;
    }
    snprintf(set->names[set->count], sizeof(set->names[0]), "%s", name);
    set->count++;
}

static int symbol_set_contains(const SymbolSet *set, const char *name) {
    int i;
    for (i = 0; i < set->count; i++) {
        if (strcmp(set->names[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

/*
 * Walk the AST and collect every qualified call's mangled symbol. Unqualified
 * calls (including local functions and builtins such as free/move) are not
 * runtime component symbols.
 */
static void collect_calls(struct ASTNode *node, SymbolSet *set) {
    int i;

    if (!node) {
        return;
    }
    switch (node->type) {
    case NODE_PROGRAM:
        for (i = 0; i < node->program.function_count; i++) {
            collect_calls(node->program.functions[i], set);
        }
        break;
    case NODE_FUNCTION:
        collect_calls(node->function.body, set);
        break;
    case NODE_BLOCK:
        for (i = 0; i < node->block.count; i++) {
            collect_calls(node->block.statements[i], set);
        }
        break;
    case NODE_RETURN:
        collect_calls(node->return_statement.expression, set);
        break;
    case NODE_IF:
        collect_calls(node->if_statement.condition, set);
        collect_calls(node->if_statement.then_body, set);
        collect_calls(node->if_statement.else_body, set);
        break;
    case NODE_WHILE:
        collect_calls(node->while_statement.condition, set);
        collect_calls(node->while_statement.body, set);
        break;
    case NODE_FOR:
        collect_calls(node->for_statement.initializer, set);
        collect_calls(node->for_statement.condition, set);
        collect_calls(node->for_statement.update, set);
        collect_calls(node->for_statement.body, set);
        break;
    case NODE_DEFER:
        collect_calls(node->defer_statement.body, set);
        break;
    case NODE_VAR_DECL:
        collect_calls(node->var_decl.initializer, set);
        break;
    case NODE_ASSIGN:
        collect_calls(node->assign.expression, set);
        break;
    case NODE_BINARY:
        collect_calls(node->binary.left, set);
        collect_calls(node->binary.right, set);
        break;
    case NODE_CALL:
        if (strchr(node->call.name, '.') != NULL) {
            char mangled[MAX_NAME * 2];
            mangle_symbol(node->call.name, mangled, sizeof(mangled));
            symbol_set_add(set, mangled);
        }
        for (i = 0; i < node->call.argument_count; i++) {
            collect_calls(node->call.arguments[i], set);
        }
        break;
    case NODE_EXPRESSION_STATEMENT:
        collect_calls(node->expression_statement.expression, set);
        break;
    case NODE_ADDR:
    case NODE_DEREF:
        collect_calls(node->unary.operand, set);
        break;
    case NODE_DEREF_ASSIGN:
        collect_calls(node->deref_assign.target, set);
        collect_calls(node->deref_assign.expression, set);
        break;
    case NODE_STRUCT_ACCESS:
        collect_calls(node->struct_access.object, set);
        break;
    default:
        break;
    }
}

static const char *runtime_os_name(DriftOS os) {
    switch (os) {
    case DRIFT_OS_LINUX:   return "linux";
    case DRIFT_OS_MACOS:   return "macos";
    case DRIFT_OS_WINDOWS: return "windows";
    default:               return "";
    }
}

static int runtime_os_supported(DriftOS os) {
    return os == DRIFT_OS_LINUX;
}

/* ================================================================
 * SOURCE PATHS AND CACHE
 * ================================================================ */

static void expand_source_path(const char *relative, const char *os_name,
                               char *out, size_t out_size) {
    const char *cursor;
    size_t length = 0;

    for (cursor = relative; *cursor != '\0' && length + 1 < out_size; cursor++) {
        if (*cursor == '%' && cursor[1] == 's') {
            size_t os_length = strlen(os_name);
            size_t i;
            cursor++;
            for (i = 0; i < os_length && length + 1 < out_size; i++) {
                out[length++] = os_name[i];
            }
        } else {
            out[length++] = *cursor;
        }
    }
    out[length] = '\0';
}

static void copy_path(char *out, size_t out_size, const char *path) {
    size_t length = strlen(path);
    if (length >= out_size) {
        length = out_size - 1;
    }
    memcpy(out, path, length);
    out[length] = '\0';
}

static void runtime_object_path(const Toolchain *toolchain,
                                const char *build_dir,
                                const char *relative_source,
                                char *out, size_t out_size) {
    char cache_base[DRIFT_MAX_PATH];
    char cache_dir[DRIFT_MAX_PATH];
    char flat[DRIFT_MAX_PATH];
    char file[DRIFT_MAX_PATH + 16];
    const char *suffix = platform_object_suffix(toolchain->object_format);
    size_t i;
    size_t length = 0;

    platform_path_join(cache_base, sizeof(cache_base), build_dir, "runtime");
    platform_path_join(cache_dir, sizeof(cache_dir), cache_base,
                       toolchain_target_triple(toolchain));

    for (i = 0; relative_source[i] != '\0' &&
                length + 1 < sizeof(flat); i++) {
        char c = relative_source[i];
        if (c == '/' || c == '\\' || c == '.') {
            c = '_';
        }
        flat[length++] = c;
    }
    flat[length] = '\0';
    snprintf(file, sizeof(file), "%s%s", flat, suffix);
    platform_path_join(out, out_size, cache_dir, file);
}

static int object_is_stale(const char *object_path,
                           const char *const dependencies[], int count) {
    long long object_mtime = platform_file_mtime(object_path);
    int i;

    if (object_mtime < 0) {
        return 1;
    }
    for (i = 0; i < count; i++) {
        if (platform_file_mtime(dependencies[i]) > object_mtime) {
            return 1;
        }
    }
    return 0;
}

static int runtime_compile_source(const Toolchain *toolchain,
                                  const char *source_path,
                                  const char *object_path,
                                  ProcessResult *result,
                                  char *error, size_t error_size) {
    const char *arguments[12];
    char target_flag[128];
    int count = 0;

    if (result) {
        memset(result, 0, sizeof(*result));
        result->exit_code = -1;
    }

    /* The linker driver is already validated to be a C compiler driver. */
    arguments[count++] = toolchain->linker_path;
    if (toolchain->cross_compiling) {
        snprintf(target_flag, sizeof(target_flag), "--target=%s",
                 toolchain_target_triple(toolchain));
        arguments[count++] = target_flag;
    }
    arguments[count++] = "-std=c11";
    arguments[count++] = toolchain->debug ? "-g" : "-O2";
    arguments[count++] = "-c";
    arguments[count++] = source_path;
    arguments[count++] = "-o";
    arguments[count++] = object_path;
    arguments[count] = NULL;

    if (platform_run_capture(arguments, result) != 0) {
        snprintf(error, error_size,
                 "could not run C compiler '%s' for runtime source '%s'%s%s",
                 toolchain->linker_path, source_path,
                 (result->data && result->length) ? ": " : "",
                 (result->data && result->length) ? result->data : "");
        return -1;
    }
    if (result->exit_code != 0) {
        snprintf(error, error_size,
                 "runtime compilation failed for '%s' (exit code %d)%s%s",
                 source_path, result->exit_code,
                 (result->data && result->length) ? ": " : "",
                 (result->data && result->length) ? result->data : "");
        return -1;
    }
    return 0;
}

/* ================================================================
 * PLAN BUILDING
 * ================================================================ */

int runtime_plan_build(struct ASTNode *program, const Toolchain *toolchain,
                       const DriftConfig *config, RuntimePlan *plan,
                       char *error, size_t error_size) {
    SymbolSet referenced;
    char selected[MAX_RUNTIME_OBJECTS];
    char source_paths[MAX_RUNTIME_OBJECTS][MAX_COMPONENT_SOURCES][DRIFT_MAX_PATH];
    char dependency_paths[RUNTIME_DEPENDENCY_COUNT][DRIFT_MAX_PATH];
    const char *dependencies[RUNTIME_DEPENDENCY_COUNT];
    int dependency_count = 0;
    int component_sources[MAX_RUNTIME_OBJECTS];
    int any_selected = 0;
    int i;
    int j;
    const char *os_name = runtime_os_name(toolchain->target_os);

    if (!plan) {
        snprintf(error, error_size, "internal error: missing runtime plan");
        return -1;
    }
    memset(plan, 0, sizeof(*plan));
    memset(selected, 0, sizeof(selected));
    memset(component_sources, 0, sizeof(component_sources));
    memset(&referenced, 0, sizeof(referenced));

    collect_calls(program, &referenced);
    if (referenced.count == 0) {
        return 0;
    }

    /* Select components whose exported symbols are actually called. */
    for (i = 0; i < runtime_component_count; i++) {
        const RuntimeComponent *component = &runtime_components[i];
        for (j = 0; j < component->symbol_count; j++) {
            if (symbol_set_contains(&referenced, component->symbols[j])) {
                if (i >= MAX_RUNTIME_OBJECTS) {
                    snprintf(error, error_size,
                             "too many selected runtime components");
                    return -1;
                }
                selected[i] = 1;
                any_selected = 1;
                break;
            }
        }
    }

    /*
     * Check imported interfaces whose symbols have no registered component.
     * This catches unimplemented stdlib functions with a clear diagnostic
     * instead of an unresolved linker symbol.
     */
    for (i = 0; i < imported_function_count; i++) {
        const ImportedFunction *function = &imported_functions[i];
        char mangled[MAX_NAME * 2];
        int provided = 0;

        if (function->component[0] == '\0') {
            continue;
        }
        mangle_symbol(function->name, mangled, sizeof(mangled));
        if (!symbol_set_contains(&referenced, mangled)) {
            continue;
        }
        for (j = 0; j < runtime_component_count; j++) {
            int k;
            for (k = 0; k < runtime_components[j].symbol_count; k++) {
                if (strcmp(runtime_components[j].symbols[k], mangled) == 0) {
                    provided = 1;
                    break;
                }
            }
            if (provided) {
                break;
            }
        }
        if (!provided) {
            snprintf(error, error_size,
                     "runtime component '%s' has no implementation for symbol "
                     "'%s' (required by '%s')",
                     function->component, mangled, function->module);
            return -1;
        }
    }

    if (!any_selected) {
        return 0;
    }

    if (!runtime_os_supported(toolchain->target_os)) {
        for (i = 0; i < runtime_component_count; i++) {
            if (selected[i]) {
                snprintf(error, error_size,
                         "runtime component '%s' is not implemented for target "
                         "OS '%s' (supported runtime OS: linux)",
                         runtime_components[i].name, os_name);
                return -1;
            }
        }
    }

    if (!runtime_directory_set || runtime_directory[0] == '\0') {
        snprintf(error, error_size,
                 "runtime directory not found; set DRIFT_RUNTIME_DIR or place "
                 "the 'runtime' directory next to the compiler");
        return -1;
    }

    /* Resolve all selected component sources and shared headers. */
    for (i = 0; i < runtime_component_count; i++) {
        if (!selected[i]) {
            continue;
        }
        for (j = 0; j < runtime_components[i].source_count; j++) {
            char resolved[DRIFT_MAX_PATH];
            platform_path_join(resolved, sizeof(resolved), runtime_directory,
                               runtime_components[i].sources[j]);
            expand_source_path(resolved, os_name,
                               source_paths[i][j], sizeof(source_paths[i][j]));
            if (!platform_file_exists(source_paths[i][j])) {
                snprintf(error, error_size,
                         "runtime component '%s' is missing source '%s' for "
                         "target OS '%s' (in '%s')",
                         runtime_components[i].name,
                         runtime_components[i].sources[j],
                         os_name, runtime_directory);
                return -1;
            }
            if (dependency_count < RUNTIME_DEPENDENCY_COUNT) {
                copy_path(dependency_paths[dependency_count],
                          sizeof(dependency_paths[0]), source_paths[i][j]);
                dependencies[dependency_count] =
                    dependency_paths[dependency_count];
                dependency_count++;
            }
        }
        component_sources[i] = runtime_components[i].source_count;
    }

    {
        char header[DRIFT_MAX_PATH];
        const char *headers[] = { "runtime.h", "os/os.h" };
        for (i = 0; i < 2; i++) {
            platform_path_join(header, sizeof(header), runtime_directory,
                               headers[i]);
            if (dependency_count < RUNTIME_DEPENDENCY_COUNT) {
                copy_path(dependency_paths[dependency_count],
                          sizeof(dependency_paths[0]), header);
                dependencies[dependency_count] =
                    dependency_paths[dependency_count];
                dependency_count++;
            }
        }
    }

    /* Compile each source into the per-target cache directory. */
    for (i = 0; i < runtime_component_count; i++) {
        if (!selected[i]) {
            continue;
        }
        for (j = 0; j < component_sources[i]; j++) {
            char object_path[DRIFT_MAX_PATH];
            ProcessResult result;

            char parent[DRIFT_MAX_PATH];
            runtime_object_path(toolchain, config->build_dir,
                                runtime_components[i].sources[j],
                                object_path, sizeof(object_path));
            platform_path_dirname(object_path, parent, sizeof(parent));
            if (platform_mkdir_p(parent) != 0) {
                snprintf(error, error_size,
                         "could not create runtime cache directory '%s'",
                         parent);
                return -1;
            }
            if (object_is_stale(object_path, dependencies,
                                dependency_count)) {
                if (runtime_compile_source(toolchain, source_paths[i][j],
                                           object_path, &result,
                                           error, error_size) != 0) {
                    platform_free_process(&result);
                    return -1;
                }
                platform_free_process(&result);
            }
            if (plan->count >= MAX_RUNTIME_OBJECTS) {
                snprintf(error, error_size, "too many runtime object files");
                return -1;
            }
            copy_path(plan->paths[plan->count],
                      sizeof(plan->paths[0]), object_path);
            plan->count++;
        }
    }
    return 0;
}
