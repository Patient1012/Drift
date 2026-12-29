CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -O2 -I.

# Language pipeline.
COMMON_SRCS = core/main.c core/driver.c core/lexer.c core/parser.c \
              core/analysis.c codegen/codegen.c codegen/x86.c codegen/arm.c \
              toolchain/toolchain.c toolchain/config.c modules/modules.c \
              runtime/runtime_registry.c toolchain/path_utils.c \
              toolchain/platform_common.c

# Platform-specific process/path layer.
ifeq ($(OS),Windows_NT)
PLATFORM_SRCS = toolchain/platform_windows.c
BIN = drift.exe
else
PLATFORM_SRCS = toolchain/platform_posix.c
BIN = drift
endif

SRCS = $(COMMON_SRCS) $(PLATFORM_SRCS)

all: $(BIN) minicc

$(BIN): $(SRCS) core/drift.h modules/modules.h
	$(CC) $(CFLAGS) -o $@ $(SRCS)

# Keep the old executable name working for existing scripts.
minicc: $(BIN)
	cp $(BIN) minicc

test: $(BIN)
	python3 ../tests/run_tests.py --binary ./$(BIN)

clean:
	rm -f drift drift.exe minicc minicc.exe *.o *.obj
	rm -rf build

.PHONY: all minicc test clean