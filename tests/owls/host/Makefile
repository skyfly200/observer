# Host-side runner for the OWLS protocol unit tests.
#
# The module under test (src/owls.c) has no Zephyr dependencies, so the
# ztest suite in tests/owls/src/main.c can be built and run with any C
# compiler via the shim in zephyr/ztest.h - no Zephyr SDK required:
#
#     make -C tests/owls/host run
#
# In a Zephyr workspace, run the same suite properly with twister:
#
#     west twister -T tests/owls -p native_sim
#
# SPDX-License-Identifier: MIT

CC      ?= cc
CFLAGS  ?= -std=c11 -Wall -Wextra -Werror -g
ROOT    := ../../..

SRCS := $(ROOT)/src/owls.c ../src/main.c ztest_main.c

owls_test: $(SRCS) $(ROOT)/src/owls.h zephyr/ztest.h
	$(CC) $(CFLAGS) -I. -I$(ROOT)/src -o $@ $(SRCS)

.PHONY: run clean
run: owls_test
	./owls_test

clean:
	rm -f owls_test
