CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -O2

# Language pipeline.
COMMON_SRCS = main.c driver.c lexer.c parser.c analysis.c codegen.c x86.c arm.c \
              toolchain.c config.c modules.c

# Platform-specific process/path layer.
ifeq ($(OS),Windows_NT)
PLATFORM_SRCS = platform_windows.c
BIN = drift.exe
else
PLATFORM_SRCS = platform_posix.c
BIN = drift
endif

SRCS = $(COMMON_SRCS) $(PLATFORM_SRCS)

all: $(BIN) minicc

$(BIN): $(SRCS) drift.h modules.h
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
