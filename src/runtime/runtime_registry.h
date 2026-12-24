#ifndef DRIFT_RUNTIME_REGISTRY_H
#define DRIFT_RUNTIME_REGISTRY_H

/*
 * runtime_registry.h - compiler-side registry of runtime components.
 *
 * A runtime component is a set of C sources plus the mangled symbols it
 * exports. Components are selected by matching the qualified symbols actually
 * called in the compiled program, so programs that do not use a component do
 * not pay for compiling or linking it.
 */

#include "../core/drift.h"

/* Object files that must be linked alongside the generated program object. */
typedef struct {
    char paths[MAX_RUNTIME_OBJECTS][DRIFT_MAX_PATH];
    int count;
} RuntimePlan;

/* Discover the runtime directory from the environment or compiler path. */
void runtime_init_directory(const char *compiler_path);

/*
 * Select, compile (with an mtime cache), and return the runtime objects needed
 * by `program` for the selected `toolchain`. Returns 0 on success; on failure
 * returns -1 and writes a diagnostic to `error`.
 */
int runtime_plan_build(struct ASTNode *program, const Toolchain *toolchain,
                       const DriftConfig *config, RuntimePlan *plan,
                       char *error, size_t error_size);

#endif /* DRIFT_RUNTIME_REGISTRY_H */
