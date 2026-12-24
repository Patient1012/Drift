#ifndef MODULES_H
#define MODULES_H

#include "../core/drift.h"

/*
 * modules.h - module resolution for the Drift import system.
 *
 * Provides a centralised mechanism for resolving imported module names to
 * filesystem paths, distinguishing standard-library modules (std. prefix)
 * from user modules, and preventing duplicate imports.
 *
 * The type definitions (ModuleKind, Module, imported_modules,
 * stdlib_directory, stdlib_directory_set) are declared in drift.h.
 */

/*
 * Register the modules named in an import statement.
 * Returns 0 on success, -1 on error (too many modules).
 * Duplicate module names are silently ignored (not an error).
 */
int module_register_import(const char *names[], int count);

/*
 * Resolve a module name to a filesystem path.
 * Returns 0 on success, -1 if the module cannot be found.
 * The resolved path is written to out_path.
 */
int module_resolve(const char *module_name, char *out_path, size_t out_size);

/*
 * Return 1 when the module has already been imported (duplicate check).
 */
int module_is_imported(const char *name);

/*
 * Initialise the standard library directory from the environment or relative
 * to the compiler executable. Called once at startup.
 */
void module_init_stdlib_directory(const char *compiler_path);

#endif /* MODULES_H */
