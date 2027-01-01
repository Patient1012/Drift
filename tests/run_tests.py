#!/usr/bin/env python3
"""Entry point for the Drift end-to-end test suite.

Runs all test modules (test_drift, test_enums, test_memory, test_runtime).

Usage: python3 tests/run_tests.py --binary ./drift
"""

import argparse
import os
import sys
import unittest

# Ensure the tests directory is importable when run as a script
# (e.g. `python3 tests/run_tests.py` from the project root).
tests_dir = os.path.dirname(os.path.abspath(__file__))
if tests_dir not in sys.path:
    sys.path.insert(0, tests_dir)

import helpers
import test_arrays
import test_drift
import test_enums
import test_memory
import test_runtime


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True,
                        help="path to the built drift executable")
    arguments, remaining = parser.parse_known_args()
    helpers.BINARY = os.path.abspath(arguments.binary)

    loader = unittest.TestLoader()
    suite = unittest.TestSuite()
    suite.addTests(loader.loadTestsFromTestCase(test_arrays.ArrayTests))
    suite.addTests(loader.loadTestsFromTestCase(test_drift.DriftTests))
    suite.addTests(loader.loadTestsFromTestCase(test_enums.EnumTests))
    suite.addTests(loader.loadTestsFromTestCase(test_memory.MemoryManagementTests))
    suite.addTests(loader.loadTestsFromTestCase(test_memory.NullabilityTests))
    suite.addTests(loader.loadTestsFromTestCase(test_runtime.RuntimeTests))

    runner = unittest.TextTestRunner(verbosity=2)
    result = runner.run(suite)
    sys.exit(0 if result.wasSuccessful() else 1)


if __name__ == "__main__":
    main()
