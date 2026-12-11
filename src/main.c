/*
 * main.c - program entry point.
 *
 * Calls drift_main() (defined in driver.c) with the command-line arguments.
 */

#include "drift.h"

int main(int argc, char **argv) {
    return drift_main(argc, argv);
}
