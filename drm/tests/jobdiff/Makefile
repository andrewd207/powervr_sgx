# SPDX-License-Identifier: MIT
# jobdiff: compare two GPU job dumps word by word. Build with the tests:
#   make            build the tool
#   make test       build it and run tests/run.sh
# The object lands under the tree's own build/ directory, not /tmp.
CC ?= cc
CFLAGS ?= -O2 -g
WARN = -std=c11 -Wall -Wextra -Werror -Wformat=2 -Wshadow -Wno-unused-parameter
BUILD ?= ../../../build/jobdiff
TOOL = $(BUILD)/jobdiff

.PHONY: all test clean
all: $(TOOL)

$(BUILD):
	mkdir -p $(BUILD)

$(TOOL): jobdiff.c | $(BUILD)
	$(CC) $(CFLAGS) $(WARN) jobdiff.c -o $@

test: $(TOOL)
	tests/run.sh $(TOOL)

clean:
	rm -f $(TOOL)