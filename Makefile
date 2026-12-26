# Skep - build the VM, run the tests.
#
#   make            build build/skep
#   make test       run the test suite (normal, GC-stress and low-fuel runs)
#   make san        build with ASan and UBSan and run the suite under them
#   make live       run the model-written tests against a real endpoint
#   make clean

CC      ?= cc
# The alignment options pin where functions and loops fall. Without them
# the fib benchmark moves by a tenth, either way, whenever unrelated code is
# added elsewhere, which hides real changes. gcc and clang both take them;
# for another compiler, set CFLAGS yourself.
CFLAGS  ?= -O2 -g -falign-functions=64 -falign-loops=32
WARN     = -std=c99 -pedantic -Wall -Wextra -Wshadow -Wstrict-prototypes
LDLIBS   = -lm

BUILD   ?= build
SRC      = src/heap.c src/object.c src/interp.c src/prims.c src/compile.c \
           src/vat.c src/wire.c src/image.c src/debug.c src/main.c
HDR      = src/skep.h src/vm.h
PRELUDE  = $(BUILD)/prelude_data.c

all: $(BUILD)/skep

$(BUILD)/embed: tools/embed.c Makefile
	@mkdir -p $(BUILD)
	$(CC) $(WARN) -O1 -o $@ tools/embed.c

# The prelude, Smalltalk's names for what it does, and dates and times, as
# one source.
LIB = lib/prelude.skep lib/smalltalk.skep lib/time.skep
$(PRELUDE): $(LIB) $(BUILD)/embed
	cat $(LIB) > $(BUILD)/prelude.skep
	$(BUILD)/embed $(BUILD)/prelude.skep $@ skep_prelude

# The Makefile is listed so that a change of options rebuilds.
$(BUILD)/skep: $(SRC) $(HDR) $(PRELUDE) Makefile
	$(CC) $(WARN) $(CFLAGS) -Isrc -o $@ $(SRC) $(PRELUDE) $(LDLIBS)

test: $(BUILD)/skep
	@sh tests/run.sh $(BUILD)/skep

san:
	@$(MAKE) --no-print-directory BUILD=build-san \
	    CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" test

# Run tests/live against a real model. See tests/live/run.sh.
#   make live                      the default model
#   make live MODELS="a b"         these models, one after another
live: $(BUILD)/skep
	@sh tests/live/run.sh $(BUILD)/skep $(MODELS)

clean:
	rm -rf build build-san

.PHONY: all test san live clean
