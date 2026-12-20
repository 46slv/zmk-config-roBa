# Host tests for the roba_pointer processor (MIT).
# -I paths: tests/pointer is the working directory.
CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -pedantic -O2
CPPFLAGS += -Istubs -I../../include -I../../src

TARGETS := test_pointer_s1 test_pointer_s0

.PHONY: test clean

test: $(TARGETS)
	./test_pointer_s1
	./test_pointer_s0

test_pointer_s1: test_pointer.c ../../src/input_processor_roba_pointer.c ../../src/roba_pointer_math.h ../../include/zmk/roba_pointer_runtime.h $(wildcard stubs/*.h stubs/*/*.h stubs/*/*/*.h)
	$(CC) $(CFLAGS) $(CPPFLAGS) -DCONFIG_SETTINGS=1 -o $@ test_pointer.c

test_pointer_s0: test_pointer.c ../../src/input_processor_roba_pointer.c ../../src/roba_pointer_math.h ../../include/zmk/roba_pointer_runtime.h $(wildcard stubs/*.h stubs/*/*.h stubs/*/*/*.h)
	$(CC) $(CFLAGS) $(CPPFLAGS) -DCONFIG_SETTINGS=0 -o $@ test_pointer.c

clean:
	rm -f $(TARGETS) $(TARGETS:%=%.exe)
