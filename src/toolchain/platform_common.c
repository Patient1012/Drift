/*
 * platform_common.c - host-independent platform naming helpers.
 *
 * These values depend only on the target enums, not on the host OS, so both
 * POSIX and Windows builds share one implementation.
 */

#include "../core/drift.h"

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
