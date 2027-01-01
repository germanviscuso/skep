# Skep - build the VM, run the tests.
#
#   make            build build/skep
#   make test       run the test suite (normal, GC-stress and low-fuel runs)
#   make san        build with ASan and UBSan and run the suite under them
#   make live       run the model-written tests against a real endpoint
#   make bench      time the benchmarks, against Python, Lua and Node
#   make bench-against REF=commit   the same on two builds, run in turn
#   make dist       what a release has to download for this machine, in build/dist
#   make seed       compile the kernel a build starts from anew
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
SRC      = src/heap.c src/object.c src/interp.c src/prims.c \
           src/vat.c src/wire.c src/environment.c src/debug.c src/snap.c \
           src/journal.c src/verify.c src/parts.c src/load.c \
           src/crypt.c src/monocypher.c src/main.c
HDR      = src/skep.h src/vm.h src/monocypher.h
BUILTIN  = $(BUILD)/kernel_data.c

# The kernel: the Skep code that defines the built-in objects, one file
# for each kind, in the order they are read. A file may use what the
# files before it define.
KERNEL   = kernel/object.skep kernel/boolean.skep kernel/number.skep \
           kernel/block.skep kernel/collection.skep kernel/array.skep kernel/string.skep kernel/large.skep \
           kernel/error.skep kernel/port.skep kernel/vat.skep \
           kernel/environment.skep kernel/debug.skep kernel/promise.skep \
           kernel/mirror.skep kernel/resolver.skep kernel/compiler.skep \
           kernel/runner.skep kernel/host.skep
# The libraries built in on top of it: agents whose methods a model
# writes, Smalltalk's names, dates and times. `make LIBS=` builds a
# program with the kernel alone.
LIBS     = lib/collections.skep lib/agent.skep lib/smalltalk.skep \
           lib/time.skep \
           lib/os.skep lib/edit.skep lib/stream.skep lib/bytes.skep lib/json.skep \
           lib/tool.skep lib/gate.skep lib/answer.skep lib/kept.skep \
           lib/code.skep lib/task.skep lib/chat.skep lib/search.skep lib/memory.skep lib/crew.skep \
           lib/net.skep lib/serve.skep lib/prompt.skep lib/mcp.skep \
           lib/mcpclient.skep lib/random.skep lib/wire.skep lib/noise.skep lib/test.skep \
           lib/parser.skep lib/http.skep lib/web.skep lib/mcpweb.skep lib/mcpsite.skep \
           lib/place.skep lib/view.skep lib/find.skep lib/source.skep lib/package.skep lib/filing.skep lib/editpage.skep lib/editor.skep \
           lib/links.skep

# A make that was asked for by name runs itself once more for the same
# thing, and says how long that took. The makes it runs within itself
# (MAKELEVEL is then not 0) do the work, and say nothing of time.
TIMED = all test san tsan live bench bench-against seed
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

# The kernel is compiled by the compiler in Skep, which is part of the
# kernel. So a build starts from a kernel that was compiled before and is
# kept, boot/seed.kernel, and goes:
#
#   skep-first      the VM with that seed inside. What it is for is to run
#                   tools/kernel.skep once, and to write the boot image
#   kernel.parts    the kernel and the libraries as they are now, compiled
#   boot.image      the built-in objects made from that, written out
#   skep            the VM with the boot image inside, which starts from it
#
# The seed's own compiler has to understand the kernel's text and nothing
# more, so it is made anew (`make seed`) when the language the kernel is
# written in has changed, and not when the kernel has.
#
# For a build that cannot run what it builds, set HOSTCC to a compiler for
# this machine: an image written here is good for any 64-bit target of the
# same byte order.
HOSTCC  ?= $(CC)
BOOT     = $(BUILD)/boot_data.c
OBJ      = $(BUILD)/obj
OBJS     = $(SRC:src/%.c=$(OBJ)/%.o)
ifeq ($(HOSTCC),$(CC))
HOSTOBJ  = $(OBJ)
else
HOSTOBJ  = $(BUILD)/hostobj
$(HOSTOBJ)/%.o: src/%.c $(HDR) Makefile
	@mkdir -p $(HOSTOBJ)
	$(HOSTCC) $(WARN) $(CFLAGS) -Isrc -c -o $@ $<
endif
HOSTOBJS = $(SRC:src/%.c=$(HOSTOBJ)/%.o)
SEED     = boot/seed.kernel
# What tools/kernel.skep itself needs of the libraries.
SEEDLIBS = lib/collections.skep lib/smalltalk.skep lib/os.skep lib/stream.skep

# The Makefile is listed so that a change of options rebuilds.
$(OBJ)/%.o: src/%.c $(HDR) Makefile
	@mkdir -p $(OBJ)
	$(CC) $(WARN) $(CFLAGS) -Isrc -c -o $@ $<

# A stage has one of the two inside, and none of the other.
$(BUILD)/none.c: Makefile
	@mkdir -p $(BUILD)
	printf '#include <stddef.h>\nconst char skep_boot[] = {0};\nconst size_t skep_boot_len = 0;\n' > $@
$(BUILD)/no_seed.c: Makefile
	@mkdir -p $(BUILD)
	printf '#include <stddef.h>\nconst char skep_seed[] = {0};\nconst size_t skep_seed_len = 0;\n' > $@

$(BUILD)/seed_data.c: $(SEED) $(BUILD)/embed
	$(BUILD)/embed $(SEED) $@ skep_seed

$(BUILD)/skep-first: $(HOSTOBJS) $(BUILTIN) $(BUILD)/none.c $(BUILD)/seed_data.c
	$(HOSTCC) $(CFLAGS) -o $@ $(HOSTOBJS) $(BUILTIN) $(BUILD)/none.c $(BUILD)/seed_data.c $(LDLIBS)

$(BUILD)/kernel.parts: $(BUILD)/skep-first tools/kernel.skep
	$(BUILD)/skep-first tools/kernel.skep $@ $(KERNEL) $(LIBS)

$(BOOT): $(BUILD)/kernel.parts
	$(BUILD)/skep-first --kernel $(BUILD)/kernel.parts --write-boot $(BUILD)/boot.image
	$(BUILD)/embed $(BUILD)/boot.image $@ skep_boot

$(BUILD)/skep: $(OBJS) $(BUILTIN) $(BOOT) $(BUILD)/no_seed.c
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(BUILTIN) $(BOOT) $(BUILD)/no_seed.c $(LDLIBS)

# The program and what it is used with as a .tgz, for a release. With
# TAG=v1.2.3 that has to be the version (docs/RELEASES.md).
dist: $(BUILD)/skep
	@mkdir -p $(BUILD)/dist
	@$(BUILD)/skep tools/dist.skep $(BUILD)/skep $(BUILD)/dist $(if $(TAG),'$(TAG)')

ifneq ($(MAKELEVEL),0)
# The suite runs on the program as built, which starts from its boot
# environment, and it must really have started from it. Then the fixed point: the
# kernel that the seed's compiler made has a compiler of its own, which
# must make the same of the kernel's text, and the built-in objects made
# from that are the same bytes. Last, a program is built with the kernel
# and no library, and runs every test that is not about a library
# (tests/libraries.txt lists those): the kernel may not come to need what
# is built on it.
test: $(BUILD)/skep
	@$(BUILD)/skep tests/run_tests.skep $(BUILD)/skep
	@$(BUILD)/skep --stats -e 1 2>&1 | grep -q 'from the boot image' || \
	    { echo "FAIL the program did not start from its boot image"; exit 1; }
	@echo "ok: the boot image"
	@$(BUILD)/skep tools/kernel.skep $(BUILD)/kernel.again $(KERNEL) $(LIBS)
	@cmp -s $(BUILD)/kernel.again $(BUILD)/kernel.parts || \
	    { echo "FAIL the kernel compiles itself to something else than the seed does"; exit 1; }
	@$(BUILD)/skep --verify --kernel $(BUILD)/kernel.again --write-boot $(BUILD)/boot.again
	@cmp -s $(BUILD)/boot.again $(BUILD)/boot.image || \
	    { echo "FAIL that kernel gives another boot image"; exit 1; }
	@echo "ok: the kernel, compiled by itself, is the same kernel"
	@$(MAKE) --no-print-directory BUILD=$(BUILD)/alone OBJ=$(OBJ) LIBS= \
	    $(BUILD)/alone/skep > /dev/null
	@echo "and the kernel alone, with no library built in:"
	@$(BUILD)/skep tests/run_tests.skep $(BUILD)/alone/skep --kernel
	@echo "and on several threads:"
	@$(BUILD)/skep tests/run_threads.skep $(BUILD)/skep $(THREAD_RUNS)
	@$(BUILD)/skep tests/run_serve.skep $(BUILD)/skep

# Make the seed anew, from the kernel as it is now. It is kept in the
# repository, so this is done only when the seed there can no longer
# compile the kernel's text, or before it comes to that: a new piece of
# syntax is first put into the compiler, then into the seed, and only then
# used in the kernel.
seed: $(BUILD)/skep
	$(BUILD)/skep tools/kernel.skep --seed $(BUILD)/seed.kernel $(KERNEL) $(SEEDLIBS)
	$(BUILD)/skep --kernel $(BUILD)/seed.kernel tools/kernel.skep $(BUILD)/kernel.again $(KERNEL) $(LIBS)
	cmp $(BUILD)/kernel.again $(BUILD)/kernel.parts
	cp $(BUILD)/seed.kernel $(SEED)

# How often each threaded test is run in each of its ways.
THREAD_RUNS ?= 5

san:
	@$(MAKE) --no-print-directory BUILD=build-san \
	    CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" test

# The threaded tests under the thread sanitizer, which reports memory two
# threads touch without the lock, whether or not it went wrong this time.
tsan:
	@$(MAKE) --no-print-directory BUILD=build-tsan \
	    CFLAGS="-O1 -g -fsanitize=thread" build-tsan/skep > /dev/null
	@build-tsan/skep tests/run_threads.skep build-tsan/skep $(THREAD_RUNS)

# Run tests/live against a real model. See tests/run_live.skep.
#   make live                      the newest of each kind the endpoint has
#   make live MODELS=list          which those are, and what else there is
#   make live MODELS="a b"         these models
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

.PHONY: all test san tsan live bench bench-against seed dist clean
