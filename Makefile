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
           src/vat.c src/wire.c src/image.c src/debug.c src/snap.c \
           src/journal.c \
           src/main.c
HDR      = src/skep.h src/vm.h
PRELUDE  = $(BUILD)/prelude_data.c

all: $(BUILD)/skep

$(BUILD)/embed: tools/embed.c Makefile
	@mkdir -p $(BUILD)
	$(HOSTCC) $(WARN) -O1 -o $@ tools/embed.c

# The prelude, Smalltalk's names for what it does, and dates and times, as
# one source.
LIB = lib/prelude.skep lib/smalltalk.skep lib/time.skep
$(PRELUDE): $(LIB) $(BUILD)/embed
	cat $(LIB) > $(BUILD)/prelude.skep
	$(BUILD)/embed $(BUILD)/prelude.skep $@ skep_prelude

# The program is built twice. The first has no boot image in it and makes
# its built-in objects by compiling the prelude; it is run once, here, to
# write them out. The second has that image inside and starts from it.
# For a build that cannot run what it builds, set HOSTCC to a compiler for
# this machine: an image written here is good for any 64-bit target of
# the same byte order, and a target it is not good for compiles the
# prelude at each start instead.
HOSTCC  ?= $(CC)
BOOT     = $(BUILD)/boot_data.c

$(BUILD)/no_boot.c: Makefile
	@mkdir -p $(BUILD)
	printf '#include <stddef.h>\nconst char skep_boot[] = {0};\nconst size_t skep_boot_len = 0;\n' > $@

$(BUILD)/skep-first: $(SRC) $(HDR) $(PRELUDE) $(BUILD)/no_boot.c Makefile
	$(HOSTCC) $(WARN) $(CFLAGS) -Isrc -o $@ $(SRC) $(PRELUDE) $(BUILD)/no_boot.c $(LDLIBS)

$(BOOT): $(BUILD)/skep-first $(BUILD)/embed
	$(BUILD)/skep-first --write-boot $(BUILD)/boot.image
	$(BUILD)/embed $(BUILD)/boot.image $@ skep_boot

# The Makefile is listed so that a change of options rebuilds.
$(BUILD)/skep: $(SRC) $(HDR) $(PRELUDE) $(BOOT) Makefile
	$(CC) $(WARN) $(CFLAGS) -Isrc -o $@ $(SRC) $(PRELUDE) $(BOOT) $(LDLIBS)

# The suite runs on the program as built, which starts from its boot
# image, and again on the first-stage program, which compiles the prelude.
# The image must come out the same when written a second time, and the
# program must really have started from it.
test: $(BUILD)/skep
	@sh tests/run.sh $(BUILD)/skep
	@echo "and compiling the prelude at each start:"
	@sh tests/run.sh $(BUILD)/skep-first
	@$(BUILD)/skep --write-boot $(BUILD)/boot.again
	@cmp -s $(BUILD)/boot.again $(BUILD)/boot.image || \
	    { echo "FAIL the boot image differs when written again"; exit 1; }
	@$(BUILD)/skep --stats -e 1 2>&1 | grep -q 'from the boot image' || \
	    { echo "FAIL the program did not start from its boot image"; exit 1; }
	@echo "ok: the boot image"
	@rm -f $(BUILD)/skep-test.image
	@cd $(BUILD) && ./skep-first --save skep-test.image \
	    $(CURDIR)/tests/image/exit.skep > /dev/null && \
	    ./skep --load skep-test.image $(CURDIR)/tests/image/exit.next | \
	    cmp -s - $(CURDIR)/tests/image/exit.next.expected || \
	    { echo "FAIL an image saved by the first stage, loaded by the second"; exit 1; }
	@echo "ok: an image saved by one stage and loaded by the other"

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
