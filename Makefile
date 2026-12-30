# Skep - build the VM, run the tests.
#
#   make            build build/skep
#   make test       run the test suite (normal, GC-stress and low-fuel runs)
#   make san        build with ASan and UBSan and run the suite under them
#   make live       run the model-written tests against a real endpoint
#   make bench      time the benchmarks, against Python, Lua and Node
#   make bench-against REF=commit   the same on two builds, run in turn
#   make clean
#
# Each of these but the last says how long it took when it is over,
# whether or not it went well.

CC      ?= cc
# The alignment options pin where functions and loops fall. Without them
# the fib benchmark moves by a tenth, either way, whenever unrelated code is
# added elsewhere, which hides real changes. gcc and clang both take them;
# for another compiler, set CFLAGS yourself.
CFLAGS  ?= -O2 -g -falign-functions=64 -falign-loops=32
WARN     = -std=c99 -pedantic -Wall -Wextra -Wshadow -Wstrict-prototypes
# Threads are the command-line host's (src/main.c), not the VM's.
LDLIBS   = -lm -pthread

BUILD   ?= build
SRC      = src/heap.c src/object.c src/interp.c src/prims.c src/compile.c \
           src/vat.c src/wire.c src/image.c src/debug.c src/snap.c \
           src/journal.c src/verify.c src/parts.c src/load.c \
           src/main.c
HDR      = src/skep.h src/vm.h
BUILTIN  = $(BUILD)/kernel_data.c

# The kernel: the Skep code that defines the built-in objects, one file
# for each kind, in the order they are read. A file may use what the
# files before it define.
KERNEL   = kernel/object.skep kernel/boolean.skep kernel/number.skep \
           kernel/block.skep kernel/string.skep kernel/array.skep \
           kernel/error.skep kernel/port.skep kernel/vat.skep \
           kernel/image.skep kernel/debug.skep kernel/promise.skep \
           kernel/mirror.skep kernel/resolver.skep kernel/compiler.skep \
           kernel/runner.skep kernel/host.skep
# The libraries built in on top of it: agents whose methods a model
# writes, Smalltalk's names, dates and times. `make LIBS=` builds a
# program with the kernel alone.
LIBS     = lib/collections.skep lib/agent.skep lib/smalltalk.skep \
           lib/time.skep \
           lib/os.skep lib/edit.skep lib/stream.skep lib/json.skep \
           lib/tool.skep lib/gate.skep lib/answer.skep lib/kept.skep \
           lib/code.skep lib/task.skep lib/memory.skep lib/crew.skep \
           lib/net.skep lib/serve.skep lib/prompt.skep lib/mcp.skep \
           lib/mcpclient.skep

# A make that was asked for by name runs itself once more for the same
# thing, and says how long that took. The makes it runs within itself
# (MAKELEVEL is then not 0) do the work, and say nothing of time.
TIMED = all test san tsan live bench bench-against
ifeq ($(MAKELEVEL),0)
START := $(shell date +%s)
$(TIMED):
	@$(MAKE) --no-print-directory $@; status=$$?; \
	    took=$$(( $$(date +%s) - $(START) )); \
	    if [ $$took -ge 60 ]; then \
	        echo "took $$(( took / 60 )) min $$(( took % 60 )) s"; \
	    else \
	        echo "took $$took s"; \
	    fi; \
	    exit $$status
else
all: $(BUILD)/skep
endif

$(BUILD)/embed: tools/embed.c Makefile
	@mkdir -p $(BUILD)
	$(HOSTCC) $(WARN) -O1 -o $@ tools/embed.c

# The kernel and the libraries as one source, inside the program.
$(BUILTIN): $(KERNEL) $(LIBS) $(BUILD)/embed Makefile
	cat $(KERNEL) $(LIBS) > $(BUILD)/kernel.skep
	$(BUILD)/embed $(BUILD)/kernel.skep $@ skep_kernel

# The program is built twice. The first has no boot image in it and makes
# its built-in objects by compiling the kernel; it is run once, here, to
# write them out. The second has that image inside and starts from it.
# For a build that cannot run what it builds, set HOSTCC to a compiler for
# this machine: an image written here is good for any 64-bit target of
# the same byte order, and a target it is not good for compiles the
# kernel at each start instead.
HOSTCC  ?= $(CC)
BOOT     = $(BUILD)/boot_data.c

$(BUILD)/no_boot.c: Makefile
	@mkdir -p $(BUILD)
	printf '#include <stddef.h>\nconst char skep_boot[] = {0};\nconst size_t skep_boot_len = 0;\n' > $@

$(BUILD)/skep-first: $(SRC) $(HDR) $(BUILTIN) $(BUILD)/no_boot.c Makefile
	$(HOSTCC) $(WARN) $(CFLAGS) -Isrc -o $@ $(SRC) $(BUILTIN) $(BUILD)/no_boot.c $(LDLIBS)

$(BOOT): $(BUILD)/skep-first $(BUILD)/embed
	$(BUILD)/skep-first --write-boot $(BUILD)/boot.image
	$(BUILD)/embed $(BUILD)/boot.image $@ skep_boot

# The Makefile is listed so that a change of options rebuilds.
$(BUILD)/skep: $(SRC) $(HDR) $(BUILTIN) $(BOOT) Makefile
	$(CC) $(WARN) $(CFLAGS) -Isrc -o $@ $(SRC) $(BUILTIN) $(BOOT) $(LDLIBS)

ifneq ($(MAKELEVEL),0)
# The suite runs on the program as built, which starts from its boot
# image, and again on the first-stage program, which compiles the kernel.
# The image must come out the same when written a second time, and the
# program must really have started from it. Last, a program is built with
# the kernel and no library, and runs every test that is not about a
# library (tests/libraries.txt lists those): the kernel may not come to
# need what is built on it.
test: $(BUILD)/skep
	@$(BUILD)/skep tests/run_tests.skep $(BUILD)/skep
ifndef ONE_STAGE
	@echo "and compiling the kernel at each start:"
	@$(BUILD)/skep tests/run_tests.skep $(BUILD)/skep-first
endif
	@$(BUILD)/skep --write-boot $(BUILD)/boot.again
	@cmp -s $(BUILD)/boot.again $(BUILD)/boot.image || \
	    { echo "FAIL the boot image differs when written again"; exit 1; }
	@$(BUILD)/skep --stats -e 1 2>&1 | grep -q 'from the boot image' || \
	    { echo "FAIL the program did not start from its boot image"; exit 1; }
	@echo "ok: the boot image"
	@$(BUILD)/skep tools/kernel.skep $(BUILD)/kernel.skep $(BUILD)/kernel.parts
	@$(BUILD)/skep --verify --kernel $(BUILD)/kernel.parts --write-boot $(BUILD)/boot.skep
	@cmp -s $(BUILD)/boot.skep $(BUILD)/boot.image || \
	    { echo "FAIL the kernel compiled in Skep gives another boot image"; exit 1; }
	@$(BUILD)/skep --kernel $(BUILD)/kernel.parts tools/kernel.skep \
	    $(BUILD)/kernel.skep $(BUILD)/kernel.again
	@cmp -s $(BUILD)/kernel.again $(BUILD)/kernel.parts || \
	    { echo "FAIL that kernel compiles itself to something else"; exit 1; }
	@echo "ok: the kernel compiled in Skep, by itself, is the same kernel"
	@rm -f $(BUILD)/skep-test.image
	@cd $(BUILD) && ./skep-first --save skep-test.image \
	    $(CURDIR)/tests/image/exit.skep > /dev/null && \
	    ./skep --load skep-test.image $(CURDIR)/tests/image/exit.next | \
	    cmp -s - $(CURDIR)/tests/image/exit.next.expected || \
	    { echo "FAIL an image saved by the first stage, loaded by the second"; exit 1; }
	@echo "ok: an image saved by one stage and loaded by the other"
	@$(MAKE) --no-print-directory BUILD=$(BUILD)/alone LIBS= \
	    $(BUILD)/alone/skep-first > /dev/null
	@echo "and the kernel alone, with no library built in:"
	@$(BUILD)/skep tests/run_tests.skep $(BUILD)/alone/skep-first --kernel
	@echo "and on several threads:"
	@$(BUILD)/skep tests/run_threads.skep $(BUILD)/skep $(THREAD_RUNS)
	@$(BUILD)/skep tests/run_serve.skep $(BUILD)/skep

# How often each threaded test is run in each of its ways.
THREAD_RUNS ?= 5

# The suite is run on the program as built, and not once more on the first
# stage: that is the same C, which has compiled the kernel to get here.
san:
	@$(MAKE) --no-print-directory BUILD=build-san ONE_STAGE=1 \
	    CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" test

# The threaded tests under the thread sanitizer, which reports memory two
# threads touch without the lock, whether or not it went wrong this time.
tsan:
	@$(MAKE) --no-print-directory BUILD=build-tsan \
	    CFLAGS="-O1 -g -fsanitize=thread" build-tsan/skep > /dev/null
	@build-tsan/skep tests/run_threads.skep build-tsan/skep 10

# Run tests/live against a real model. See tests/run_live.skep.
#   make live                      the default model
#   make live MODELS="a b"         these models, one after another
live: $(BUILD)/skep
	@$(BUILD)/skep tests/run_live.skep $(BUILD)/skep $(MODELS)

# How fast it is: every benchmark against Python, Lua and Node, where those are
# installed, and the programs of many vats on one thread and on several.
bench: $(BUILD)/skep
	@$(BUILD)/skep bench/run.skep $(BUILD)/skep
	@echo
	@$(BUILD)/skep bench/threads.skep $(BUILD)/skep

# Whether a change made it slower: another commit is built beside this
# one with the same options, and each benchmark is run on the two in
# turn. See bench/against.skep.
#   make bench-against               against the commit before this one
#   make bench-against REF=ORIG_HEAD after a pull, against where it was
#   make bench-against REF=HEAD      what is not committed, against what is
REF ?= HEAD~1
bench-against: $(BUILD)/skep
	@git worktree prune
	@rm -rf $(BUILD)/ref
	@git worktree add -q --detach $(BUILD)/ref $(REF)
	@$(MAKE) --no-print-directory -C $(BUILD)/ref BUILD=build > /dev/null
	@echo "before: $$(git rev-parse --short $(REF))    after: this build"
	@$(BUILD)/skep bench/against.skep $(BUILD)/ref/build/skep $(BUILD)/skep $(RUNS)
	@git worktree remove --force $(BUILD)/ref

endif

clean:
	rm -rf build build-san build-tsan

.PHONY: all test san tsan live bench bench-against clean
