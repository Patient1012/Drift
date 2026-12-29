/*
 * driver.c - program entry point, command-line interface, configuration,
 *            and compilation pipeline.
 *
 * The language pipeline is unchanged:
 *
 *   read the file -> lex + parse -> emit assembly
 *
 * The driver adds the toolchain stages:
 *
 *   emit assembly -> assemble -> link -> run
 *
 * Platform-specific process and path handling lives in platform_posix.c or
 * platform_windows.c; tool discovery and command lines live in toolchain.c.
 */

#include "drift.h"
#include "../modules/modules.h"
#include "../runtime/runtime_registry.h"
#include <stdio.h>

#include <ctype.h>
#include <errno.h>
#include <string.h>

#define MAX_PROGRAM_ARGUMENTS 128

typedef enum {
    COMMAND_NONE,
    COMMAND_BUILD,
    COMMAND_COMPILE,
    COMMAND_RUN,
    COMMAND_EMIT_ASM,
    COMMAND_CLEAN,
    COMMAND_DOCTOR,
    COMMAND_HELP,
    COMMAND_VERSION
} Command;

typedef struct {
    Command command;
    const char *input;
    const char *program_arguments[MAX_PROGRAM_ARGUMENTS];
    int program_argument_count;
    char output[DRIFT_MAX_PATH];
    int has_output;
    char config_path[DRIFT_MAX_PATH];
    int has_config_path;
    int has_keep_intermediates;
    int keep_intermediates;
    int has_debug;
    int debug;
    int verbose;
    DriftConfig overrides;
} Options;

/* ================================================================
 * FILE READING
 * ================================================================ */

/*
 * Read the whole file into a NUL-terminated buffer. The lexer needs the
 * final '\0' to recognise end of input.
 */
char *read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    long length;
    char *buffer;

    if (!file) {
        fprintf(stderr, "drift: error: could not open '%s': %s\n",
                path, strerror(errno));
        if (fatal_cleanup) {
            fatal_cleanup();
        }
        exit(1);
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        length = -1;
    } else {
        length = ftell(file);
    }
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fprintf(stderr, "drift: error: could not read '%s'\n", path);
        fclose(file);
        if (fatal_cleanup) {
            fatal_cleanup();
        }
        exit(1);
    }

    buffer = allocate((size_t)length + 1);
    if (fread(buffer, 1, (size_t)length, file) != (size_t)length) {
        fprintf(stderr, "drift: error: could not read '%s'\n", path);
        fclose(file);
        free(buffer);
        if (fatal_cleanup) {
            fatal_cleanup();
        }
        exit(1);
    }

    buffer[length] = '\0';
    fclose(file);
    return buffer;
}

/* ================================================================
 * USAGE AND HELP
 * ================================================================ */

void print_usage(void) {
    fprintf(stderr,
            "Usage: drift <command> [options] <file.drf>\n"
            "Run 'drift --help' for the complete command reference.\n");
}

static void print_help(FILE *stream) {
    fprintf(stream,
"Drift %s - native compiler for the Drift language\n"
"\n"
"Usage:\n"
"  drift <command> [options] <file.drf>\n"
"\n"
"Commands:\n"
"  build <file>          Compile, assemble, and link a native executable.\n"
"  compile <file>        Emit assembly to stdout (or to --output).\n"
"  emit-asm <file>       Write assembly to the build directory (or --output).\n"
"  run <file> [-- args]  Build and run the program, forwarding its exit code.\n"
"  clean                 Remove generated build artifacts.\n"
"  doctor                Report detected tools and configuration problems.\n"
"  version               Print the compiler version.\n"
"  help                  Show this help.\n"
"\n"
"Options:\n"
"  -o, --output <path>          Output path (use '-' for stdout with emit-asm).\n"
"  -b, --build-dir <dir>        Build output directory (default: build).\n"
"      --target-os <os>         Target operating system: linux, macos, windows.\n"
"  -arch, --target-arch <arch>  Target architecture: x86_64, arm64.\n"
"      --assembler <path>       Explicit assembler executable or name.\n"
"      --linker <path>          Explicit linker driver executable or name.\n"
"      --config <path>          Configuration file (default: drift.toml).\n"
"      --keep-intermediates     Keep generated .s and object files.\n"
"      --no-keep-intermediates  Remove intermediate files after building.\n"
"      --debug                  Select debug build mode.\n"
"      --release                Select release build mode.\n"
"  -v, --verbose                Print toolchain details during run.\n"
"  -h, --help                   Show this help.\n"
"  -V, --version                Print the compiler version.\n"
"\n"
"Legacy form:\n"
"  drift [-arch x86_64|arm64] [-macos] <file.drf>\n"
"      Emits assembly to stdout. This preserves the original CLI behaviour.\n"
"\n"
"Configuration keys in drift.toml:\n"
"  target_os, target_arch, assembler, linker, build_dir, output_name,\n"
"  keep_intermediates, debug\n"
"\n"
"Environment variables:\n"
"  DRIFT_TARGET_OS, DRIFT_TARGET_ARCH, DRIFT_ASSEMBLER, DRIFT_LINKER,\n"
"  DRIFT_BUILD_DIR, DRIFT_OUTPUT_NAME, DRIFT_KEEP_INTERMEDIATES,\n"
"  DRIFT_DEBUG, DRIFT_CONFIG, DRIFT_STDLIB_DIR, DRIFT_RUNTIME_DIR\n",
            DRIFT_VERSION);
}

/* ================================================================
 * OPTION PARSING
 * ================================================================ */

static int option_value(int argc, char **argv, int *index,
                        const char *option, const char **value) {
    if (*index + 1 >= argc) {
        fprintf(stderr, "drift: error: option '%s' requires a value\n", option);
        return -1;
    }
    *index += 1;
    *value = argv[*index];
    return 0;
}

static int parse_target_os(const char *value, DriftConfig *config) {
    if (config_parse_os(value, &config->target_os) != 0) {
        fprintf(stderr,
                "drift: error: unknown target operating system '%s' "
                "(expected linux, macos, or windows)\n", value);
        return -1;
    }
    config->has_target_os = 1;
    return 0;
}

static int parse_target_arch(const char *value, DriftConfig *config) {
    if (config_parse_arch(value, &config->target_arch) != 0) {
        fprintf(stderr,
                "drift: error: unknown target architecture '%s' "
                "(expected x86_64 or arm64)\n", value);
        return -1;
    }
    config->has_target_arch = 1;
    return 0;
}

static Command command_from_name(const char *name) {
    if (strcmp(name, "build") == 0) {
        return COMMAND_BUILD;
    }
    if (strcmp(name, "compile") == 0) {
        return COMMAND_COMPILE;
    }
    if (strcmp(name, "run") == 0) {
        return COMMAND_RUN;
    }
    if (strcmp(name, "emit-asm") == 0 || strcmp(name, "emit_asm") == 0) {
        return COMMAND_EMIT_ASM;
    }
    if (strcmp(name, "clean") == 0) {
        return COMMAND_CLEAN;
    }
    if (strcmp(name, "doctor") == 0) {
        return COMMAND_DOCTOR;
    }
    if (strcmp(name, "help") == 0) {
        return COMMAND_HELP;
    }
    if (strcmp(name, "version") == 0) {
        return COMMAND_VERSION;
    }
    return COMMAND_NONE;
}

static int command_takes_input(Command command) {
    return command == COMMAND_BUILD || command == COMMAND_COMPILE ||
           command == COMMAND_RUN || command == COMMAND_EMIT_ASM;
}

static int parse_options(int argc, char **argv, Options *options) {
    int index;

    memset(options, 0, sizeof(*options));
    config_init(&options->overrides);
    options->command = COMMAND_NONE;

    for (index = 1; index < argc; index++) {
        const char *argument = argv[index];
        const char *value;

        if (strcmp(argument, "--") == 0) {
            if (options->command != COMMAND_RUN) {
                fprintf(stderr,
                        "drift: error: '--' is only valid with the run command\n");
                return -1;
            }
            index++;
            while (index < argc) {
                if (options->program_argument_count >= MAX_PROGRAM_ARGUMENTS) {
                    fprintf(stderr, "drift: error: too many program arguments\n");
                    return -1;
                }
                options->program_arguments[options->program_argument_count++] =
                    argv[index++];
            }
            break;
        }

        if (argument[0] == '-' && argument[1] != '\0') {
            if (strcmp(argument, "-h") == 0 ||
                strcmp(argument, "--help") == 0) {
                options->command = COMMAND_HELP;
            } else if (strcmp(argument, "-V") == 0 ||
                       strcmp(argument, "--version") == 0) {
                options->command = COMMAND_VERSION;
            } else if (strcmp(argument, "-v") == 0 ||
                       strcmp(argument, "--verbose") == 0) {
                options->verbose = 1;
            } else if (strcmp(argument, "-o") == 0 ||
                       strcmp(argument, "--output") == 0) {
                if (option_value(argc, argv, &index, argument, &value) != 0) {
                    return -1;
                }
                snprintf(options->output, sizeof(options->output), "%s", value);
                options->has_output = 1;
            } else if (strcmp(argument, "-b") == 0 ||
                       strcmp(argument, "--build-dir") == 0) {
                if (option_value(argc, argv, &index, argument, &value) != 0) {
                    return -1;
                }
                snprintf(options->overrides.build_dir,
                         sizeof(options->overrides.build_dir), "%s", value);
                options->overrides.has_build_dir = 1;
            } else if (strcmp(argument, "--target-os") == 0 ||
                       strcmp(argument, "--os") == 0) {
                if (option_value(argc, argv, &index, argument, &value) != 0) {
                    return -1;
                }
                if (parse_target_os(value, &options->overrides) != 0) {
                    return -1;
                }
            } else if (strcmp(argument, "-arch") == 0 ||
                       strcmp(argument, "--target-arch") == 0 ||
                       strcmp(argument, "--arch") == 0) {
                if (option_value(argc, argv, &index, argument, &value) != 0) {
                    return -1;
                }
                if (parse_target_arch(value, &options->overrides) != 0) {
                    return -1;
                }
            } else if (strcmp(argument, "-macos") == 0) {
                if (parse_target_os("macos", &options->overrides) != 0) {
                    return -1;
                }
            } else if (strcmp(argument, "--assembler") == 0) {
                if (option_value(argc, argv, &index, argument, &value) != 0) {
                    return -1;
                }
                snprintf(options->overrides.assembler,
                         sizeof(options->overrides.assembler), "%s", value);
                options->overrides.has_assembler = 1;
            } else if (strcmp(argument, "--linker") == 0) {
                if (option_value(argc, argv, &index, argument, &value) != 0) {
                    return -1;
                }
                snprintf(options->overrides.linker,
                         sizeof(options->overrides.linker), "%s", value);
                options->overrides.has_linker = 1;
            } else if (strcmp(argument, "--config") == 0) {
                if (option_value(argc, argv, &index, argument, &value) != 0) {
                    return -1;
                }
                snprintf(options->config_path,
                         sizeof(options->config_path), "%s", value);
                options->has_config_path = 1;
            } else if (strcmp(argument, "--keep-intermediates") == 0 ||
                       strcmp(argument, "--keep") == 0) {
                options->has_keep_intermediates = 1;
                options->keep_intermediates = 1;
            } else if (strcmp(argument, "--no-keep-intermediates") == 0) {
                options->has_keep_intermediates = 1;
                options->keep_intermediates = 0;
            } else if (strcmp(argument, "--debug") == 0) {
                options->has_debug = 1;
                options->debug = 1;
            } else if (strcmp(argument, "--release") == 0) {
                options->has_debug = 1;
                options->debug = 0;
            } else {
                fprintf(stderr, "drift: error: unknown option '%s'\n", argument);
                return -1;
            }
            continue;
        }

        if (options->command == COMMAND_NONE) {
            Command named = command_from_name(argument);
            if (named != COMMAND_NONE) {
                options->command = named;
            } else {
                /* Preserve the original CLI: `drift file.drf > file.s`. */
                options->command = COMMAND_COMPILE;
                options->input = argument;
            }
            continue;
        }

        if (command_takes_input(options->command) && !options->input) {
            options->input = argument;
            continue;
        }

        fprintf(stderr, "drift: error: unexpected argument '%s'\n", argument);
        return -1;
    }

    if (options->command == COMMAND_NONE) {
        if (options->input) {
            options->command = COMMAND_COMPILE;
        } else {
            options->command = COMMAND_HELP;
        }
    }

    if (command_takes_input(options->command) && !options->input) {
        fprintf(stderr, "drift: error: the %s command requires a source file\n",
                options->command == COMMAND_BUILD ? "build" :
                options->command == COMMAND_RUN ? "run" :
                options->command == COMMAND_EMIT_ASM ? "emit-asm" : "compile");
        return -1;
    }

    if (options->has_output && options->command == COMMAND_RUN) {
        fprintf(stderr,
                "drift: error: run does not accept --output; use build and "
                "then run the executable\n");
        return -1;
    }

    return 0;
}

/* ================================================================
 * CONFIGURATION MERGING
 * ================================================================ */

static void merge_overrides(DriftConfig *config, const Options *options) {
    const DriftConfig *overrides = &options->overrides;

    if (overrides->has_target_os) {
        config->target_os = overrides->target_os;
        config->has_target_os = 1;
    }
    if (overrides->has_target_arch) {
        config->target_arch = overrides->target_arch;
        config->has_target_arch = 1;
    }
    if (overrides->has_assembler) {
        snprintf(config->assembler, sizeof(config->assembler), "%s",
                 overrides->assembler);
        config->has_assembler = 1;
    }
    if (overrides->has_linker) {
        snprintf(config->linker, sizeof(config->linker), "%s",
                 overrides->linker);
        config->has_linker = 1;
    }
    if (overrides->has_build_dir) {
        snprintf(config->build_dir, sizeof(config->build_dir), "%s",
                 overrides->build_dir);
        config->has_build_dir = 1;
    }
    if (overrides->has_output_name) {
        snprintf(config->output_name, sizeof(config->output_name), "%s",
                 overrides->output_name);
        config->has_output_name = 1;
    }
    if (options->has_keep_intermediates) {
        config->keep_intermediates = options->keep_intermediates;
        config->has_keep_intermediates = 1;
    }
    if (options->has_debug) {
        config->debug = options->debug;
        config->has_debug = 1;
    }
}

static int load_configuration(const Options *options, DriftConfig *config,
                              char *config_path, size_t config_path_size,
                              int *has_config_path) {
    char error[DRIFT_MAX_MESSAGE];
    const char *environment_config;
    int result;

    config_init(config);
    config_path[0] = '\0';
    *has_config_path = 0;

    if (options->has_config_path) {
        snprintf(config_path, config_path_size, "%s", options->config_path);
        *has_config_path = 1;
    } else {
        environment_config = getenv("DRIFT_CONFIG");
        if (environment_config && environment_config[0] != '\0') {
            snprintf(config_path, config_path_size, "%s", environment_config);
            *has_config_path = 1;
        } else if (platform_file_exists(DRIFT_CONFIG_FILE)) {
            snprintf(config_path, config_path_size, "%s", DRIFT_CONFIG_FILE);
            *has_config_path = 1;
        }
    }

    if (*has_config_path) {
        result = config_load(config, config_path, error, sizeof(error));
        if (result < 0) {
            fprintf(stderr, "drift: error: %s\n", error);
            return -1;
        }
        if (result > 0) {
            fprintf(stderr, "drift: error: configuration file '%s' not found\n",
                    config_path);
            return -1;
        }
    }

    if (config_apply_environment(config, error, sizeof(error)) != 0) {
        fprintf(stderr, "drift: error: %s\n", error);
        return -1;
    }
    merge_overrides(config, options);
    return 0;
}

/* ================================================================
 * TARGET STATE AND ASSEMBLY GENERATION
 * ================================================================ */

static void set_target_globals(const Toolchain *toolchain) {
    target_os = toolchain->target_os;
    target_arch = toolchain->target_arch;
    target_object_format = toolchain->object_format;
    target_is_macos = target_os == DRIFT_OS_MACOS;
    target_is_windows = target_os == DRIFT_OS_WINDOWS;
    target_is_elf = target_object_format == DRIFT_FORMAT_ELF;
}

static int compile_to_assembly(const char *input_path, const char *output_path,
                               struct ASTNode **program_out) {
    char *source_buffer;
    struct ASTNode *program;
    FILE *assembly_stream = stdout;
    int close_stream = 0;

    if (output_path && strcmp(output_path, "-") != 0) {
        assembly_stream = fopen(output_path, "wb");
        if (!assembly_stream) {
            fprintf(stderr, "drift: error: could not create '%s': %s\n",
                    output_path, strerror(errno));
            return -1;
        }
        close_stream = 1;
    }

    source_buffer = read_file(input_path);
    source = source_buffer;
    source_position = 0;
    current_line = 1;
    next_label_id = 0;
    local_count = 0;
    frame_size = 0;
    float_literal_count = 0;
    source_path = input_path;
    output = assembly_stream;

    next_token();
    program = parse_program();
    program_root = program;

    /* Register and resolve imported modules. */
    {
        int i;
        for (i = 0; i < program->program.import_count; i++) {
            const char *names[MAX_IMPORTS];
            int j;
            for (j = 0; j < program->program.imports[i]->import_statement.count; j++) {
                names[j] = program->program.imports[i]->import_statement.names[j];
            }
            if (module_register_import(names,
                                         program->program.imports[i]->import_statement.count) != 0) {
                fprintf(stderr,
                        "drift: error: too many modules in import statement\n");
                free(source_buffer);
                source_path = NULL;
                return -1;
            }
        }

        /* Resolve every imported module and report missing ones. */
        for (i = 0; i < imported_module_count; i++) {
            char resolved[DRIFT_MAX_PATH];
            if (module_resolve(imported_modules[i].name,
                               resolved, sizeof(resolved)) != 0) {
                fprintf(stderr,
                        "drift: error: could not resolve module '%s'\n"
                        "  No matching module file found.\n",
                        imported_modules[i].name);
                free(source_buffer);
                source_path = NULL;
                return -1;
            }
        }

        /* Load function prototypes exported by the resolved modules. */
        module_load_interfaces();
    }

    /* Ownership/lifetime checks (compile-time). */
    analyze_program(program);

    if (target_arch == TARGET_X86_64) {
        generate_x86_program(program);
    } else {
        generate_arm_program(program);
    }

    if (close_stream) {
        if (fclose(assembly_stream) != 0) {
            fprintf(stderr, "drift: error: could not write '%s'\n", output_path);
            free(source_buffer);
            source_path = NULL;
            return -1;
        }
    }
    if (program_out) {
        *program_out = program;
    }
    free(source_buffer);
    source_path = NULL;
    output = stdout;
    return 0;
}

/* ================================================================
 * PATH HELPERS FOR BUILD PRODUCTS
 * ================================================================ */

static int has_suffix(const char *text, const char *suffix) {
    size_t text_length = strlen(text);
    size_t suffix_length = strlen(suffix);
    return text_length >= suffix_length &&
           strcmp(text + text_length - suffix_length, suffix) == 0;
}

static void executable_name(const char *name, DriftOS os,
                            char *out, size_t out_size) {
    const char *suffix = platform_exe_suffix(os);
    if (suffix[0] != '\0' && has_suffix(name, suffix)) {
        snprintf(out, out_size, "%s", name);
    } else {
        snprintf(out, out_size, "%s%s", name, suffix);
    }
}

static int ensure_parent_directory(const char *path) {
    char directory[DRIFT_MAX_PATH];
    platform_path_dirname(path, directory, sizeof(directory));
    if (directory[0] == '\0' || strcmp(directory, ".") == 0) {
        return 0;
    }
    if (platform_mkdir_p(directory) != 0) {
        fprintf(stderr, "drift: error: could not create directory '%s'\n",
                directory);
        return -1;
    }
    return 0;
}

static void build_product_paths(const char *input, const DriftConfig *config,
                                const char *explicit_output,
                                char *assembly_path, size_t assembly_size,
                                char *object_path, size_t object_size,
                                char *executable_path, size_t executable_size) {
    char stem[DRIFT_MAX_PATH];
    char name[DRIFT_MAX_PATH];
    char object_file[DRIFT_MAX_PATH];
    char executable_file[DRIFT_MAX_PATH];
    const char *base_name = config->has_output_name
                                ? config->output_name : NULL;

    platform_path_stem(input, stem, sizeof(stem));
    if (!base_name || base_name[0] == '\0') {
        base_name = stem;
    }

    snprintf(name, sizeof(name), "%s", base_name);

    snprintf(assembly_path, assembly_size, "%s", "");
    {
        char file[DRIFT_MAX_PATH + 8];
        snprintf(file, sizeof(file), "%s.s", stem);
        platform_path_join(assembly_path, assembly_size,
                           config->build_dir, file);
    }
    snprintf(object_file, sizeof(object_file), "%s%s", stem,
             platform_object_suffix(target_object_format));
    platform_path_join(object_path, object_size, config->build_dir, object_file);

    executable_name(name, target_os, executable_file, sizeof(executable_file));
    if (explicit_output && explicit_output[0] != '\0') {
        const char *suffix = platform_exe_suffix(target_os);
        if (suffix[0] != '\0' && !has_suffix(explicit_output, suffix)) {
            snprintf(executable_path, executable_size, "%s%s",
                     explicit_output, suffix);
        } else {
            snprintf(executable_path, executable_size, "%s", explicit_output);
        }
    } else {
        platform_path_join(executable_path, executable_size,
                           config->build_dir, executable_file);
    }
}

/* ================================================================
 * BUILD PIPELINE
 * ================================================================ */

static void print_tool_failure(const char *stage, int exit_code,
                               const ProcessResult *result) {
    fprintf(stderr, "drift: error: %s failed", stage);
    if (exit_code >= 0) {
        fprintf(stderr, " (exit code %d)", exit_code);
    }
    fprintf(stderr, "\n");
    if (result && result->data && result->length > 0) {
        fputs(result->data, stderr);
        if (result->data[result->length - 1] != '\n') {
            fputc('\n', stderr);
        }
    }
}

static int validate_toolchain(const Toolchain *toolchain) {
    if (!toolchain->assembler_found) {
        fprintf(stderr,
                "drift: error: assembler not found: '%s'\n"
                "  Install the assembler or configure one with --assembler, "
                "DRIFT_ASSEMBLER, or assembler in drift.toml.\n",
                toolchain->assembler);
        return -1;
    }
    if (toolchain->assembler_kind == TOOL_KIND_GNU_AS &&
        toolchain->object_format != DRIFT_FORMAT_ELF) {
        fprintf(stderr,
                "drift: error: GNU as is only compatible with ELF targets\n"
                "  The selected target uses %s output. Configure clang as the "
                "assembler for macOS or Windows targets.\n",
                toolchain->object_format == DRIFT_FORMAT_MACHO
                    ? "Mach-O" : "COFF");
        return -1;
    }
    if (!toolchain->linker_found) {
        fprintf(stderr,
                "drift: error: linker not found: '%s'\n"
                "  Install a linker driver (cc, clang, or gcc) or configure "
                "one with --linker, DRIFT_LINKER, or linker in drift.toml.\n",
                toolchain->linker);
        return -1;
    }
    if (toolchain->linker_kind != TOOL_KIND_DRIVER) {
        fprintf(stderr,
                "drift: error: linker '%s' is not supported directly\n"
                "  Configure a compiler driver such as clang or cc; Drift uses "
                "the driver to invoke the system linker with the correct C "
                "runtime startup files.\n",
                toolchain->linker);
        return -1;
    }
    return 0;
}

static int build_executable(const char *input, const DriftConfig *config,
                            const Toolchain *toolchain,
                            const char *explicit_output, int announce) {
    char assembly_path[DRIFT_MAX_PATH];
    char object_path[DRIFT_MAX_PATH];
    char executable_path[DRIFT_MAX_PATH];
    char error[DRIFT_MAX_MESSAGE];
    const char *object_paths[MAX_RUNTIME_OBJECTS + 1];
    RuntimePlan runtime_plan;
    struct ASTNode *program = NULL;
    ProcessResult result;
    int object_count = 0;
    int i;

    if (validate_toolchain(toolchain) != 0) {
        return -1;
    }

    build_product_paths(input, config, explicit_output,
                        assembly_path, sizeof(assembly_path),
                        object_path, sizeof(object_path),
                        executable_path, sizeof(executable_path));

    if (platform_mkdir_p(config->build_dir) != 0) {
        fprintf(stderr, "drift: error: could not create build directory '%s'\n",
                config->build_dir);
        return -1;
    }
    if (ensure_parent_directory(executable_path) != 0) {
        return -1;
    }

    if (announce) {
        toolchain_print_selection(toolchain, stdout);
    }

    if (compile_to_assembly(input, assembly_path, &program) != 0) {
        return -1;
    }

    if (toolchain_assemble(toolchain, assembly_path, object_path,
                           &result, NULL, 0) != 0) {
        print_tool_failure("assembler", result.exit_code, &result);
        platform_free_process(&result);
        if (!config->keep_intermediates) {
            remove(assembly_path);
        }
        return -1;
    }
    if (result.exit_code != 0) {
        print_tool_failure("assembler", result.exit_code, &result);
        platform_free_process(&result);
        if (!config->keep_intermediates) {
            remove(assembly_path);
        }
        return -1;
    }
    platform_free_process(&result);

    object_paths[object_count++] = object_path;
    if (runtime_plan_build(program, toolchain, config, &runtime_plan,
                           error, sizeof(error)) != 0) {
        fprintf(stderr, "drift: error: %s\n", error);
        if (!config->keep_intermediates) {
            remove(assembly_path);
            remove(object_path);
        }
        return -1;
    }
    for (i = 0; i < runtime_plan.count; i++) {
        object_paths[object_count++] = runtime_plan.paths[i];
    }

    if (toolchain_link(toolchain, object_paths, object_count,
                       executable_path, &result, NULL, 0) != 0) {
        print_tool_failure("linker", result.exit_code, &result);
        platform_free_process(&result);
        if (!config->keep_intermediates) {
            remove(assembly_path);
            remove(object_path);
        }
        return -1;
    }
    if (result.exit_code != 0) {
        print_tool_failure("linker", result.exit_code, &result);
        platform_free_process(&result);
        if (!config->keep_intermediates) {
            remove(assembly_path);
            remove(object_path);
        }
        return -1;
    }
    platform_free_process(&result);

    if (!config->keep_intermediates) {
        remove(assembly_path);
        remove(object_path);
    }

    if (announce) {
        printf("Built %s\n", executable_path);
    }
    return 0;
}

/* ================================================================
 * COMMANDS
 * ================================================================ */

static int command_compile(const Options *options, const Toolchain *toolchain) {
    const char *output_path = options->has_output ? options->output : NULL;

    set_target_globals(toolchain);
    if (output_path && strcmp(output_path, "-") != 0) {
        if (ensure_parent_directory(output_path) != 0) {
            return 1;
        }
    }
    if (compile_to_assembly(options->input, output_path, NULL) != 0) {
        return 1;
    }
    if (output_path && strcmp(output_path, "-") != 0) {
        printf("Wrote %s\n", output_path);
    }
    return 0;
}

static int command_emit_asm(const Options *options,
                            const DriftConfig *config,
                            const Toolchain *toolchain) {
    char stem[DRIFT_MAX_PATH];
    char default_path[DRIFT_MAX_PATH];
    char file[DRIFT_MAX_PATH + 8];
    const char *output_path;

    set_target_globals(toolchain);

    if (options->has_output) {
        output_path = options->output;
    } else {
        platform_path_stem(options->input, stem, sizeof(stem));
        snprintf(file, sizeof(file), "%s.s", stem);
        platform_path_join(default_path, sizeof(default_path),
                           config->build_dir, file);
        output_path = default_path;
        if (platform_mkdir_p(config->build_dir) != 0) {
            fprintf(stderr, "drift: error: could not create build directory '%s'\n",
                    config->build_dir);
            return 1;
        }
    }

    if (strcmp(output_path, "-") != 0) {
        if (ensure_parent_directory(output_path) != 0) {
            return 1;
        }
    }
    if (compile_to_assembly(options->input, output_path, NULL) != 0) {
        return 1;
    }
    if (strcmp(output_path, "-") != 0) {
        printf("Wrote %s\n", output_path);
    }
    return 0;
}

static int command_build(const Options *options, const DriftConfig *config,
                         const Toolchain *toolchain) {
    set_target_globals(toolchain);
    if (build_executable(options->input, config, toolchain,
                         options->has_output ? options->output : NULL, 1) != 0) {
        return 1;
    }
    return 0;
}

static char cleanup_directory[DRIFT_MAX_PATH];

static void cleanup_temporary_directory(void) {
    if (cleanup_directory[0] != '\0') {
        platform_remove_tree(cleanup_directory);
        cleanup_directory[0] = '\0';
    }
}

static int command_run(const Options *options, const DriftConfig *config,
                       const Toolchain *toolchain) {
    DriftConfig run_config = *config;
    char temporary_directory[DRIFT_MAX_PATH];
    char executable_path[DRIFT_MAX_PATH];
    char name[DRIFT_MAX_PATH];
    char stem[DRIFT_MAX_PATH];
    char executable_file[DRIFT_MAX_PATH];
    const char *arguments[MAX_PROGRAM_ARGUMENTS + 2];
    int argument_count = 0;
    int exit_code = 1;
    int result;
    char error[DRIFT_MAX_MESSAGE];
    int use_temporary =
        !(config->has_keep_intermediates && config->keep_intermediates);

    set_target_globals(toolchain);

    if (use_temporary) {
        if (platform_make_temp_dir(temporary_directory,
                                   sizeof(temporary_directory), "run") != 0) {
            fprintf(stderr, "drift: error: could not create a temporary "
                            "directory for the build\n");
            return 1;
        }
        snprintf(cleanup_directory, sizeof(cleanup_directory), "%s",
                 temporary_directory);
        fatal_cleanup = cleanup_temporary_directory;
        snprintf(run_config.build_dir, sizeof(run_config.build_dir), "%s",
                 temporary_directory);
        run_config.has_build_dir = 1;
    }

    platform_path_stem(options->input, stem, sizeof(stem));
    if (run_config.has_output_name && run_config.output_name[0] != '\0') {
        snprintf(name, sizeof(name), "%s", run_config.output_name);
    } else {
        snprintf(name, sizeof(name), "%s", stem);
    }
    executable_name(name, target_os, executable_file, sizeof(executable_file));
    platform_path_join(executable_path, sizeof(executable_path),
                       run_config.build_dir, executable_file);

    if (options->verbose) {
        toolchain_print_selection(toolchain, stderr);
    }

    if (build_executable(options->input, &run_config, toolchain,
                         executable_path, 0) != 0) {
        cleanup_temporary_directory();
        fatal_cleanup = NULL;
        return 1;
    }

    arguments[argument_count++] = executable_path;
    {
        int index;
        for (index = 0; index < options->program_argument_count; index++) {
            arguments[argument_count++] = options->program_arguments[index];
        }
    }
    arguments[argument_count] = NULL;

    result = platform_run_inherit(arguments, &exit_code, error, sizeof(error));
    cleanup_temporary_directory();
    fatal_cleanup = NULL;

    if (result != 0) {
        fprintf(stderr, "drift: error: %s\n", error);
        return 1;
    }
    return exit_code;
}

static int command_clean(const DriftConfig *config) {
    const char *directory = config->build_dir;

    if (!directory || directory[0] == '\0' || strcmp(directory, ".") == 0 ||
        strcmp(directory, "..") == 0 || strcmp(directory, "/") == 0 ||
        strcmp(directory, "\\") == 0 ||
        (strlen(directory) == 3 && directory[1] == ':' &&
         (directory[2] == '/' || directory[2] == '\\'))) {
        fprintf(stderr,
                "drift: error: refusing to clean unsafe build directory '%s'\n",
                directory ? directory : "");
        return 1;
    }

    if (!platform_file_exists(directory)) {
        printf("Nothing to clean in %s\n", directory);
        return 0;
    }
    if (platform_remove_tree(directory) != 0) {
        fprintf(stderr, "drift: error: could not remove '%s'\n", directory);
        return 1;
    }
    printf("Removed %s\n", directory);
    return 0;
}

static int command_doctor(const DriftConfig *config,
                          const char *config_path, int has_config_path,
                          const Toolchain *toolchain) {
    char problems[DRIFT_MAX_PROBLEMS][256];
    int problem_count = 0;

    if (!toolchain->assembler_found) {
        snprintf(problems[problem_count], sizeof(problems[problem_count]),
                 "assembler not found: '%.180s'", toolchain->assembler);
        problem_count++;
    }
    if (!toolchain->linker_found) {
        snprintf(problems[problem_count], sizeof(problems[problem_count]),
                 "linker not found: '%.180s'", toolchain->linker);
        problem_count++;
    } else if (toolchain->linker_kind != TOOL_KIND_DRIVER) {
        snprintf(problems[problem_count], sizeof(problems[problem_count]),
                 "linker '%.150s' is a raw linker; configure a compiler driver",
                 toolchain->linker);
        problem_count++;
    }
    if (toolchain->cross_compiling && problem_count < DRIFT_MAX_PROBLEMS) {
        snprintf(problems[problem_count], sizeof(problems[problem_count]),
                 "cross-compilation is selected; the target sysroot and "
                 "runtime libraries must be installed");
        problem_count++;
    }

    toolchain_print_report(toolchain, config,
                           has_config_path ? config_path : NULL,
                           problems, problem_count, stdout);

    if (problem_count == 0) {
        return 0;
    }
    /* Cross-compilation alone is a warning, not an unavailable toolchain. */
    if (toolchain->assembler_found && toolchain->linker_found &&
        toolchain->linker_kind == TOOL_KIND_DRIVER) {
        return 0;
    }
    return 1;
}

/* ================================================================
 * ENTRY POINT
 * ================================================================ */

int main(int argc, char **argv) {
    Options options;
    DriftConfig config;
    Toolchain toolchain;
    char config_path[DRIFT_MAX_PATH];
    char error[DRIFT_MAX_MESSAGE];
    int has_config_path = 0;

    if (parse_options(argc, argv, &options) != 0) {
        print_usage();
        return 1;
    }

    switch (options.command) {
    case COMMAND_HELP:
        print_help(stdout);
        return 0;
    case COMMAND_VERSION:
        printf("drift %s\n", DRIFT_VERSION);
        return 0;
    default:
        break;
    }

    if (load_configuration(&options, &config, config_path,
                           sizeof(config_path), &has_config_path) != 0) {
        return 1;
    }

    if (toolchain_resolve(&toolchain, &config, error, sizeof(error)) != 0) {
        fprintf(stderr, "drift: error: %s\n", error);
        return 1;
    }

    module_init_stdlib_directory(argv[0]);
    runtime_init_directory(argv[0]);

    switch (options.command) {
    case COMMAND_COMPILE:
        return command_compile(&options, &toolchain);
    case COMMAND_EMIT_ASM:
        return command_emit_asm(&options, &config, &toolchain);
    case COMMAND_BUILD:
        return command_build(&options, &config, &toolchain);
    case COMMAND_RUN:
        return command_run(&options, &config, &toolchain);
    case COMMAND_CLEAN:
        return command_clean(&config);
    case COMMAND_DOCTOR:
        return command_doctor(&config, config_path, has_config_path,
                              &toolchain);
    default:
        print_usage();
        return 1;
    }
}
