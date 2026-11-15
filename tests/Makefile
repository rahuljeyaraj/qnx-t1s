# SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
# SPDX-License-Identifier: Apache-2.0
#
# Host unit tests for the portable driver code. Needs a C99 compiler and
# GNU make, no QNX SDP.
#
#   make check
#   make check CC=gcc CFLAGS="-Wall -Wextra -Werror -fsanitize=address,undefined -g"

CC	?= cc
CFLAGS	?= -Wall -Wextra -Werror -g
# Kept out of CFLAGS so a CFLAGS given on the command line cannot drop it.
STD	= -std=c99 -pedantic
CPPFLAGS += -I../src

BUILD	= ../build/host
TESTS	= test_hdr
BINS	= $(TESTS:%=$(BUILD)/%)

HARNESS	= t.c t.h
HDRS	= ../src/oa_tc6_hdr.h

.PHONY: all check clean FORCE
.DELETE_ON_ERROR:

all: $(BINS)

check: $(BINS)
	@fail=0; \
	for t in $(BINS); do \
		echo "# $${t##*/}"; \
		$$t || fail=1; \
	done; \
	exit $$fail

# Rebuild everything when the compiler or the flags change, so a run with
# sanitizers never reuses binaries built without them.
$(BUILD)/flags: FORCE | $(BUILD)
	@echo '$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS)' | \
	    cmp -s - $@ || \
	    echo '$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS)' > $@

$(BINS): $(BUILD)/%: %.c $(HARNESS) $(HDRS) $(BUILD)/flags | $(BUILD)
	$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) -o $@ $< t.c $(LDFLAGS)

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD)
