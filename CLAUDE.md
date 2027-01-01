# Skep

A programming language and VM for agents: a live, persistent object
environment in the tradition of Smalltalk and Self. Read `SPEC.md` before
changing anything; it records the decisions and the reasons. `ROADMAP.md` is
the state file for what is done and what is next.

## Layout

```
src/skep.h      public embedding API
src/vm.h        internal definitions: values, object layouts, bytecodes
src/heap.c      allocation and the copying collector
src/object.c    strings, symbols, slot objects, message lookup
src/interp.c    the bytecode interpreter
src/prims.c     primitives
src/vat.c       vat creation, bootstrap, public API
src/wire.c      values as bytes, for crossing between vats
src/environment.c     many vats: mailboxes, promises, the scheduler
src/debug.c     halted turns: looking at their contexts, going on from one
src/snap.c      a whole environment as bytes (an image), and back
src/journal.c   what entered the environment from outside, written down and
                put in again
src/verify.c    whether the interpreter can run a method without harm
src/parts.c     a method as parts Skep code can read, and parts made
                into a method
src/load.c      the kernel, compiled before by tools/kernel.skep, put
                into a vat
src/crypt.c     what links are encrypted with, as four primitives
src/monocypher.c  the functions they are: Monocypher's, with what is not
                needed taken out. Never edited: `diff` with version 4.0.2
                has to show lines removed and none changed
src/main.c      command-line host: the ports, and the loop that keeps an
                environment going. No prompt and no file runner: those are
                lib/prompt.skep and kernel/runner.skep, which it starts
kernel/*.skep   the kernel: behaviour of the built-in objects, written in
                Skep, one file for each kind; the Makefile has the order.
                (Called the prelude before. "Kernel" never means the VM.)
                kernel/compiler.skep is the compiler, the only one there
                is. It answers parts; the VM makes methods of them.
                kernel/large.skep is arithmetic on integers beyond 63
                bits, which the VM only keeps.
                kernel/runner.skep runs a file or `-e`: a runner in the
                vat that is spoken to, a reader with the text in vat 1.
                kernel/host.skep is what the host says to an environment
lib/collections.skep  collections that grow: lists, dictionaries, sets;
                order and a hash for the values they hold
lib/agent.skep  agents and the synthesiser: methods a model writes
lib/smalltalk.skep  Smalltalk's names: wrappers only
lib/time.skep   dates and times; the clock is a port of the host's
lib/os.skep     the machine's commands, its files, and the program's
                own input, terminal and arguments, each through a port
                of the host's
lib/edit.skep   a line edited at a terminal: keys, history, pastes
lib/prompt.skep the prompt (`skep` with nothing to run) and `--ask`: a
                vat with the terminal, and the evaluator of
                lib/serve.skep
lib/json.skep   JSON text to values and back
lib/tool.skep   tools: an object's messages, or a block, as what a model
                can be told of and call
lib/gate.skep   one question to a person about all that waits for a yes
lib/answer.skep what an answer is to be when it is a value and not a
                text, and the tool a model gives it by
lib/kept.skep   what a tool answered and a model is given a name for
lib/code.skep   code a model writes over its tools, and the vat it runs in
lib/task.skep an agent asked to get something done (`ask:`): the
                model, the conversation and the loop between them
lib/chat.skep   models at a web address, in the words of chat completions: in
                the place of the `model` port, or beneath tools/driver.skep.
                What a model must know of the language to write a method
                (`primer`) is there
lib/search.skep texts found by the words in them, the closest first (BM25,
                and words that are alike by their threes of letters)
lib/memory.skep what an agent notes and is shown again: an object it holds
                in a slot named `memory`
lib/crew.skep   agents side by side in vats of their own under one
                supervisor, and budgets for what they ask of models
lib/net.skep    sockets: listeners and connections, through a port of
                the host's
lib/random.skep what nobody can guess, from a port of the host's
lib/wire.skep   values as text, for another environment: doubted when read
lib/noise.skep  the handshake two environments begin with (Noise, NK)
lib/view.skep   an object as data for whoever is to show it, and what is
                changed in it as text: mirrors, also from another vat; and
                front ends (`traits view`, `traits panel`)
lib/find.skep   who has a message and who sends it, looked for in the objects
lib/source.skep where things stand in a text of Skep, that text with some of it
                changed, and the text that makes an object
lib/place.skep  which part of a text a halted context is at: the text compiled
                again, by a compiler that notes where each message came from
lib/package.skep  packages: folders of source that an environment loads, changes,
                writes and takes out
lib/filing.skep an object, a method or all that was made written to a file as
                source, and such a file run
lib/editor.skep the editor in a browser: the desk, a vat that has what is
                on the page, makes it and does what is pressed
lib/editpage.skep  its page: HTML, style, and the script a browser runs
lib/links.skep  environments that talk to each other: doors, addresses, and the
                vats at each end of a connection. Last of the libraries,
                since it passes on every message `traits object` has
lib/stream.skep streams to write to and to read from
lib/bytes.skep  what is done with bytes: base64, SHA-256, integers
lib/test.skep   tests: cases, suites and what became of them (SUnit). A
                new library's tests are written with it
lib/parser.skep parsers made of parts, grammars, and operators
                (PetitParser)
lib/http.skep   asking web servers: http by sockets, https by curl
lib/web.skep    a web server: a site with paths, a vat for its door and one
                for each connection
lib/mcpsite.skep  an MCP server (lib/mcp.skep) at a path of a site
lib/mcpweb.skep MCP servers at a web address, for lib/mcpclient.skep
lib/serve.skep  an environment served at a socket (--serve): the evaluator,
                the vats that wait for askers, and an asker
lib/mcp.skep    MCP, the side that offers tools: a line of JSON answered
                with a line
lib/mcpclient.skep  MCP, the side that uses the tools other programs
                offer, each a command that is started and spoken to
docs/LANGUAGE.md  the tutorial: how to write Skep and how it behaves
docs/RELEASES.md  versions, and what has to be true for beta and for 1.0
docs/SECURITY.md  the security model: what is isolated, by what, and what is not
docs/TOUR.md    short sessions to try, three of them attacks on the walls. `make test` runs those that
                show an answer, and the answer has to be that
demos/          programs that use many things at once, for who comes new.
                demos/benchmark is a package with a front end in the editor;
                tests/benchmark.skep runs it with a server of its own
editors/vscode/ colours for .skep files in VS Code: a grammar, nothing to
                build. A change to the syntax is a change there too
boot/seed.kernel  the kernel compiled before, as text: what a build begins
                with. Made by `make seed`, never by hand
tools/embed.c   build tool that puts the kernel inside the binary
tools/kernel.skep  compiles the kernel and the libraries with the compiler
                in Skep, into what `--kernel FILE` starts from; the build
                runs it
tools/driver.skep  answers the `model` port from a chat endpoint: a Skep
                program that has curl carry the request
tools/dist.skep  packs what a release has to download (`make dist`)
tools/mcp.skep  an MCP server for a served environment: one tool, `eval`. A
                change to the language a model must know is a change to
                its primer
examples/       packages to try, and what tests/package.skep copies
tests/          *.skep with *.expected; NAME.replies answers the `model`
                port for test NAME; libraries.txt names the tests that
                need something from lib/. run_*.skep are not tests but
                the programs that run them: run_tests.skep for all of
                this, and run_threads, run_serve and run_live for the
                directories of those names
tests/driver/   tests that run a driver process on a pipe: stand_in.skep,
                and tools/driver.skep with endpoint.skep in place of curl
tests/repl/     the line editor, driven through a pseudo-terminal
tests/prompt/   sessions at the prompt: NAME.in is typed, NAME.expected
                is what is seen, status and all. Recorded from the
                prompt when it was C: a change here is a change to what
                a person sees
tests/image/    programs that save an image; NAME.next goes on from it in
                another process
tests/journal/  programs run with a journal, which is then rerun
tests/threads/  programs whose output does not depend on the order of
                turns, run on several threads by tests/run_threads.skep,
                which also keeps a journal of each and reruns it, and of
                tests/journal/race, whose output does depend on it
tests/serve/    an environment kept up with --serve and asked with --ask, by
                tests/run_serve.skep
tests/net/      programs that other tests start as processes of their own:
                a server, a shop with a door (tests/links_apart.skep)
tests/mcp/      MCP servers that tests/mcp_client.skep starts
tests/tool/     a program told its arguments, which leaves with a status
bench/          benchmarks, each with a Python, a Lua and a JavaScript
                version, and
                the three programs that time them (run.skep, threads.skep,
                and against.skep for two builds in turn);
                bench/threads/ has programs for bench/threads.skep only
tests/live/     programs run against a real model by `make live`; each has
                NAME.reference, replies that `make test` checks it with
```

## Commands

```
make            build build/skep: build/skep-first starts from
                boot/seed.kernel, compiles the kernel as it is now
                (build/kernel.parts) and writes build/boot.image, which
                goes into build/skep
make test       run every test three ways, check that the kernel compiles
                itself to the same bytes, and run the tests that are not
                about a library on a program with the kernel alone
make seed       compile boot/seed.kernel anew
make LIBS=      build with the kernel and no library
make san        the same under ASan and UBSan. Both run as many
                tests at a time as there are cores (SKEP_JOBS=N for
                another number)
make tsan       tests/threads under the thread sanitizer
make live       run tests/live against a real model (needs an endpoint and
                a key; see tests/run_live.skep). Not part of `make test`.
                MODELS="a b" names models, MODELS=list shows what the
                endpoint has; with neither, the newest of each kind of
                the LiteLLM endpoint's, several at once
                Each of these says how long it took when it is over.
make dist       pack the program for a release, in build/dist. A tag `vVERSION`
                that is pushed has GitHub do it on four systems and publish
                (.github/workflows/release.yml)
make bench      time every benchmark against Python, Lua and Node, and the
                programs of many vats on one thread and on several
                (bench/run.skep, bench/threads.skep)
make bench-against REF=commit   build that commit beside this one and
                run every benchmark on the two in turn (REF=HEAD: what
                is not committed against what is)
build/skep      the prompt (Skep code: lib/prompt.skep)
build/skep -e "3 + 4"
build/skep --replay tests/synthesis.replies --show-requests tests/synthesis.skep
build/skep --save FILE ...     write the whole environment to FILE when done
build/skep --load FILE ...     start from an image (`environment save: 'FILE'`
                               writes one from inside)
build/skep --journal FILE ...  keep a journal; go on from one that is there
build/skep --rerun FILE [--until N]   apply a journal
build/skep --show-journal FILE        list one
build/skep --verify ...        check every method the compiler makes
build/skep --gc-stress ...     collect at every allocation, in every vat
                               that has not spared itself; with
                               --gc-stress-boot, while the built-in
                               objects are made too (the suite does
                               that once)
build/skep --threads 4 ...     run the vats on up to four threads
build/skep --serve PATH ...    keep the environment up, answering at PATH
build/skep --ask PATH ...      speak to it: -e, a file, a prompt, --stop
build/skep tools/mcp.skep PATH   the same for an MCP client, which
                               starts it and writes to its input
build/skep FILE ARGS...        run a program; what follows its file is
                               for it (`console arguments`)
```

## Invariants to protect

1. **The core is C99 with no dependencies.** Only `src/main.c` may talk to
   the operating system, and it alone may use POSIX. The core gets
   everything else through `SkepHost` and ports.
2. **Objects move.** Never hold a `Value` or an `Obj *` in a C local across a
   call that can allocate. Keep it on the root stack (`PUSH`, `ST`, `POPN`)
   or re-read it. In primitives use `P_RECV` and `P_ARG`, which re-read.
3. **The interpreter never recurses in C.** A send creates a context; it does
   not call `vat_run`. Primitives never call back into the interpreter, not
   even to start a vat.
4. **All execution state lives in the vat's heap.** Anything that would stop
   a vat being suspended, saved or moved at a safepoint (a send or a
   backward jump) is a bug.
5. **Execution is deterministic.** The same program runs the same bytecodes
   whether it is sliced by fuel or not, and whenever the collector runs.
   With several vats that includes which vat runs next: the scheduler
   switches vats only when a turn ends, when a vat waits, or when a turn
   has used a slice of fuel, which depends on the fuel that turn has
   used and on nothing else. Fuel is spent at the same places however
   the host slices a run; the journal places what enters the environment by
   it. An answer the host has at once enters when the asking vat's go
   comes round; only what comes from outside in its own time enters
   where the host happens to be. `make test` reruns every program from its
   journal and compares saved files, so whatever lets two runs differ
   shows up there: an address used as a value, a counter kept in a C
   static, a decision that depends on how large a heap happens to be.
6. **No ambient authority.** Methods do not see the lobby. Do not add global
   lookups, and do not add primitives that reach the outside world except
   through a port. Code compiled at run time must never be able to name a
   primitive (`_` and a capital; `_` and a small letter is a private name). A
   library holds what has power (a mirror, a vat, the compiler, the
   environment, an evaluator) in no slot, from where anything could take it:
   its methods name it, `_Traits mirror on: x`. `tests/walls.skep` walks. Every
   built-in method is closed to other vats until `_Open:` opens it, at the end
   of its file: open what others are to call, and nothing that changes or
   shows the object that has it. What sends on a message whose name came from
   another vat asks `traits vat judge:for:` first.
7. **Behaviour belongs in Skep code.** What every object needs goes in
   the kernel, and the kernel never needs a library: `make test` runs it
   alone. What only some programs need is a library in `lib/`, and a test
   of it is named in `tests/libraries.txt`. Add a primitive only for what Skep
   code cannot express. The VM is kept small: it provides mechanisms and
   shows its state, and policy is Skep code. Before writing C, ask what the
   smallest thing is that the VM must do for Skep code to do the rest; a
   primitive that exposes state is better than one that decides something.
   `ROADMAP.md` lists what is still in C and is meant to leave it.
   A primitive is named in one method, a small one, and everything else
   sends that message; `tests/primitives.skep` prints which method names
   which, and `SPEC.md` ("Where primitives are named") has the few reasons
   to name one twice.
8. **The VM knows nothing about models.** Requests, prompts and checks on
   replies live in `lib/agent.skep` and in the driver.
9. **Vats share nothing they can change.** No pointer in one heap leads
   into another. What vats share is the environment's copy of the kernel,
   which nothing writes to: a primitive that changes an object must
   call `vat_frozen` for one that `is_shared` and fail at once, before it
   has changed anything and without touching a value it holds again. In
   a vat that may have its own built-in objects `vat_frozen` takes the
   copy, which moves every object, and the instruction is run again; in
   any other it is the error. A new such primitive needs a test in a vat
   that shares and may not, and one in a vat that may
   (`tests/owning.skep`). A value leaves a vat only as bytes written by `src/wire.c`,
   and the mailbox is the only structure two vats both touch. In
   `src/environment.c` every helper allocates: keep operands on the root stack,
   as its comments say.
10. **A thread touches only the vat it holds.** With `--threads` several
   threads run `work` in `src/environment.c`. What belongs to the environment
   and not to one vat (the table of vats, a mailbox, the list of changes to
   export counts, how many vats have ended) is read and written under
   the host's lock: `vat_lock(v)` for a thread running vat `v`. Another
   vat's record is read only after `vat_of`, which waits until nobody
   holds that vat and keeps the lock; its memory is never changed from
   outside (ask, as `end` and `collect` do). The lock is never held
   while Skep code runs. What a vat reads of the environment or of another vat
   in the middle of a slice has a place in the order of the run, and a
   journal has to know it: go through `vat_turn` or `vat_of`, or use what
   the slice was given as it began (`inbox_open`). A read that does
   neither makes a rerun part from its run. C99 has no atomics: there is no such thing as a
   harmless unlocked read of a word another thread writes. The core has
   no C statics that change; keep it so.

## Reflection

The system is meant to be reflective: what the VM knows about a running
environment should be reachable from Skep code as objects, through mirrors.
When adding something to the VM (a kind of object, a queue, a table, a piece of
state), decide how Skep code will see it, and say so in `SPEC.md` or put it
on the reflection list in `ROADMAP.md`. Do not add state that only C can
see without recording that it is a gap.

## Before every commit

`make test` must pass. `make san` must pass before a commit that changes
anything in `src/`, and otherwise once before each push, on what is
pushed: it looks for mistakes in the C, and Skep code only reaches them.
A change to `src/` is compiled for a Mac as well before it is pushed, since
a Mac's headers hide what is not POSIX: where there is no Mac, by
`zig cc -target aarch64-macos -c` on each file (the `ziglang` package of
pip has zig and the headers).
`make tsan` must pass after a change to `src/environment.c`, to what vats
share, or to anything a thread other than a vat's holder could reach. A new
feature needs a test in `tests/`. After a change that could make anything
slower (the interpreter, message passing, the collector, lookup, a primitive, a
kernel method that much else calls, or code moved out of C), run `make
bench-against REF=HEAD` before committing: it builds what is committed beside
what is not and runs every benchmark on the two in turn. The machine's noise is
a few percent, and a change smaller than the gap between a build's own best
and middle time is noise. Say in the commit message what was measured. Write the expected output by reasoning about it,
then check that the VM agrees; do not accept whatever the VM prints.

A change to how the language behaves, or to what the built-in objects
understand, goes into `docs/LANGUAGE.md` in the same commit. Its examples
show real output: run each one you add or touch.

The kernel and the libraries are written in ASCII (`tools/kernel.skep`
refuses anything else): the compiler says where a method's source is in
characters, and the VM finds it in bytes.

`kernel/compiler.skep` compiles every program and the kernel, so a
mistake in it is a mistake in everything, and in the next compiler. The
fixed point (`make test`), the sums in `tests/slow_texts.skep` and
`tests/compiler.skep`, and the verifier hold it. A change that should make
the same code leaves the sums as they are; if they change, say in the
commit message why they should. A new piece of syntax gets a method in
`tests/compiler.skep`, and is used in `kernel/` only once
`boot/seed.kernel` knows it: put it into the compiler, `make seed`, then
use it. A change to the instructions has to let the old seed run once, or
goes in two steps for the same reason. The seed is made anew only when it
has to be, in a commit that says so.

A statement of a file runs with the runner beneath it
(`kernel/runner.skep`). What a program can see of that is listed in
`SPEC.md` ("How a file is run"): keep the list true. The runner's own
turns in the first vat must stay few sends long, since a program may
put a limit on that vat.

A change to what a compiled kernel means that the boot image's stamp
would not see (`boot_stamp` in `src/vat.c`) needs `BOOT_FORMAT` raised.

A field added to `Vat` or to the environment that outlasts a call of
`skep_env_run` goes into `vat_record` or the header in `src/snap.c`, with
`SNAP_FORMAT` raised and a line in a test under `tests/image/` that would
fail without it. A field left out is lost when an environment is saved, and
nothing else will say so. Better: keep it in the vat's heap (invariant 4).
The same field is either put back by `snap_restore` or left alone by it
on purpose: that function is what an attempt's undo does, and it takes
back what the vat holds and not what it has used (fuel, limits, counts).

A new primitive that changes at once something that is not in the
asking vat's heap (another vat, the environment, a table in C) is refused
inside an attempt with `OUTSIDE` in `src/prims.c`, or goes through
`post` and `refs_post`, which hold. Otherwise what it did outlasts an
undo. A port is refused there already.

A new instruction, or a change to what one needs on the stack or of its
operands, is a change to `src/verify.c` and to the table in `src/debug.c`
as well as to the interpreter. A new field of a method is a new place in
its parts (`src/parts.c`), or it is lost when a method is taken apart and
put together. The verifier states what the interpreter
takes on trust: if the interpreter comes to trust more, the verifier
checks more.

A new way for the host to change an environment (a function in `src/skep.h`
that is not only a question) writes a journal entry with `journal_note`
and is applied again in `apply` in `src/journal.c`, or a rerun will not
do what the run did.

`build/skep tests/run_tests.skep build/skep --update` rewrites every
`.expected` file. Read the diff before committing it.

The test runners are Skep programs run by the program they test. When
the suite fails in a way that makes no sense, suspect the runner's own
run: `build/skep tests/run_tests.skep OTHER/skep` tests one build with
another.

`make live` talks to whatever endpoint `.env.local` or the environment
names. Never run it against a paid endpoint without being asked to, and
never commit `.env.local` or anything under `tests/live/out/`.

## Versions

Skep is in alpha. `docs/RELEASES.md` has the numbering and the conditions of each
stage. The version is written once, in `kernel/environment.skep`. A change that breaks a
program goes into `CHANGELOG.md` in the same commit, with what to write instead.

## Code from elsewhere

Skep is under the MIT License. A part that is ported or copied keeps its own
(MIT, BSD, CC0 or Apache 2.0, nothing that reaches the rest), says at the top
of its file where it is from, whose it is and what was changed, and has a
line in `THIRD-PARTY.md`, in the same commit.

## Tools are Skep programs

A new tool or script is written in Skep and run by `build/skep`, with
`processes` (lib/os.skep) to run what it needs; if Skep lacks something
the tool needs, that is the thing to build. No Python is added. What is
not Skep yet is listed in `ROADMAP.md` ("Tools in Skep") and is to move.
The Python, Lua and JavaScript files in `bench/` are not tools: they are what Skep is
timed against. The script in `lib/editpage.skep` is JavaScript because a
browser runs nothing else: it is kept small, uses no library, and decides
nothing that the environment could. After a change to it, look at the page in a
browser. No shell script is left; one Python file is,
`tests/repl/keys.py`, until Skep can hold a terminal for another program.

## Git

- Commit messages carry no attribution trailers.
- Never push without an explicit go-ahead for that push.
