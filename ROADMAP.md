# Skep roadmap

State file. Update it when a milestone item is finished or the plan changes.
The design behind each item is in `SPEC.md`.

## The path to beta

The version is 1.0.0-alpha.1. `docs/RELEASES.md` has the stages and the conditions of each.
What beta requires, in order of weight, with its number in the list below:

- [ ] environments that survive an upgrade (20)
- [ ] a settled language: resend (16), copies and guards (18), radix literals (17), and the
      open decisions of `SPEC.md`, section 10
- [ ] timers, and a limit on waiting for a promise (4)
- [ ] limits on the vats of a package and on the messages that wait for a vat (26)
- [ ] the suite on every push, on Linux and macOS; releases to download (27)

## What is next, and how large it is

Written anew 1 January 2027. The sizes are guesses made before the work:
*small* is one commit; *medium* a few, with one thing to decide; *large* a
design to be written in `SPEC.md` first, then several pieces that are each
committed and measured. What is done is ticked in the sections below.

**The wall around what is loaded**

1. The wall between vats (`SPEC.md`, "The wall between vats"), in four parts:
   - [x] what a message from another vat may name: methods, and not `_name`, no
         slot, and of what is built in only what is opened
   - [x] no way by slots from a built-in object to a mirror, `traits` or a vat
   - [x] every vat only for who holds the environment's port
   - [x] a package in a vat of its own (`packages start:`)
   - [x] `docs/SECURITY.md`, and attacks to try in `docs/TOUR.md` (22 to 24)
2. An eye from outside on it, and on the encryption of links.
3. Packages from an address, or from another environment over a link, by name,
   version and fingerprint. Medium. Then two versions side by side.

**More libraries from elsewhere**, each with its tests, after tests, parsers,
HTTP and searching:

4. Timers, and a clock that only counts forward. Small to medium: the host has
   to wake a vat. Much else waits for it (limits on waiting, MCP, links that
   are opened again, work that is done every so often).
5. Time zones by name, and durations. Small.
6. Regular expressions, or a good reason why the parser library does.
   Medium.
7. Text: Markdown, CSV, templates for HTML (the editor makes its own).
   Small each.
8. Files of a directory served, a file read and written in pieces, watching
   for a change. Small to medium.
9. A database: SQLite as a program spoken to first, and by a port if that is
   too slow. Medium.
10. What collections and streams of other Smalltalks have and these do not.
    Small, and as needed.
11. Likeness of meaning for `lib/search.skep`: vectors from a model, on the
    board or behind a port. Medium.

**The editor**

12. Code run in a context of the debugger, and breakpoints. Medium: the VM has
    neither.
13. Names completed as they are typed. Medium.
14. The tests of a library run from the page; more for a panel to show
    (charts, a text over several lines, a tick). Small.
15. An outline of an environment over a link; the same outlines at the terminal
    and in a chat (MCP Apps). Medium.

**The language**

16. `super`, or Self's resend. Small to medium: the compiler, the verifier,
    the debugger's table, the editor's grammar.
17. `16rFF`, and names with letters beyond ASCII. Small.
18. `freeze`, objects that cross as copies, and guards on what a method takes
    and answers (from E). Large, with lineages (M4).
19. Types that can be added and are checked apart. Large.

**Under it**

20. An environment that outlives a change of the kernel or the VM. Large, and
    the first thing anybody who keeps one will ask for.
21. Speed: objects that grow without a collection, caches with more than one entry,
    quick instructions for arithmetic, and then an optimiser in Skep or a compiled tier
    ("Ideas from other virtual machines", below). Medium, medium, medium, large.
22. Edge boards: a build and its measurements on one, and the NPU as an object
    that is handed over. Medium. It is what the C99 core is for.
23. The core as WebAssembly, in a browser. Medium ("On other virtual
    machines").
24. Looking up a machine's name without holding every vat up; links that send
    messages ahead (pipelining), and two environments introduced by a third.
    Small, medium, medium.
25. What is still C and need not be: the text of traces and of the journal's
    listing. Small.
26. Limits on how many vats a vat may have started, those they start included, and on how
    many messages may wait for one. Small to medium: what a sender is told when a mailbox
    is full has to be decided.
27. The suite and the sanitizers run by GitHub on every push, and releases built there
    from a tag. Written (`.github/workflows`, `tools/dist.skep`); done when both have run.
    The first run found a kind of error that was never set, read from the C stack: a
    check for memory that is read before it is written (Valgrind, or clang's sanitizer
    for it) belongs beside the other two, which do not see that.
28. Skep makes its own substrate: an environment that builds the VM it needs on a
    system that has none, and moves there. An avenue to explore, in six steps of
    which the first is small to medium ("Skep makes its own substrate", below).

## Ideas from other virtual machines (looked at 2 January 2027)

OpenSmalltalk (Cog, Spur, Sista) and DNG were read for what would make sense here, and
Skep was measured beside them: `RESEARCH.md`, "Two Smalltalk VMs", has the evidence for
each. All of these are taken, in order of what they bring for what they cost:

- [ ] 1. **An object grows without a collection.** One that has no room for a new slot is
      replaced, and every reference to it is changed by collecting the whole vat
      (`vat_become`): 4.5 ms with 400,000 objects. Instead the old object forwards to the
      new one, and who finds it puts his reference right. From Spur's lazy `become:`. A
      send finds out by itself, since its cache is keyed by the map; to be gone through is
      what reads an object without one: primitives, slots of `self`, `==`. Medium.
- [ ] 2. **`freeze` is decided before beta** (18). DNG could make no single object immutable,
      and its author had to offer ways around. A bit in the header and a check where
      slots are set are cheap now and hard to add later. Medium.
- [ ] 3. **Packages compiled before.** Parts instead of source, with what they were made from,
      checked by the verifier when they are loaded. From DNG's link libraries; the rest
      of those, a scope of their own and one object to speak to, is there
      (`packages start:`). Medium. Goes with packages from an address (3, above).
- [ ] 4. **An optimiser in Skep.** It takes the parts of methods that are sent often, puts what
      they call in its place, and answers parts. The verifier checks them, the image
      keeps them, and a program that is started from it is fast at once. No machine code,
      so it also works on a board that allows none. From Sista. To be decided first: what
      fuel such a method uses, or a journal kept before does not rerun. Large.
- [ ] 5. **A generation for new objects**, for a vat that holds much: what is made and dropped in
      a turn is then collected without copying the rest. From Spur. Medium to large.
- [ ] 6. **The VM simulated in Skep before it is translated.** The first thing to build of "low
      Skep" ("Skep makes its own substrate", step 3): the interpreter and the heap as
      objects, run and debugged in the environment, and compared with the C by
      journals. From Cog. Large.
- [ ] 7. **A JIT, if there is ever one, has a cap**: machine code in a place of fixed size, a method
      compiled at its second use, and the least used thrown out where a turn can be
      suspended. From Cog. Noted, not planned.
- [ ] 8. **Contexts on a stack**, made into objects when somebody looks. Cog's first and largest
      step; here at most 1.15 times. Only if a profile asks for it.
- [ ] 9. **Builds of every commit** to download, beside the releases. Small (27).

## Ideas from other languages (looked at 30 December 2026)

Goose, Zero, Jacquard, Jac, Unison, Quasar, tacit (capabilities tracked in
Scala 3) and the catalogue at agentlanguages.dev were read for what would
make sense here. Six are taken. The first five are done; the sixth waits for
L3 and packages.

- [x] 1. **An answer that is a value.** `ask:` answers a text. A program that
      asks for a number, a yes or one of several things should get that,
      checked, or have the model told what was wrong. From Jac's typed
      model operations and choices. Small. Done: `ask:as:`
      (`lib/answer.skep`).
- [x] 2. **Answers kept as objects.** What a tool answers goes to the model
      whole. Instead it can stay in the environment, with the model given a
      name for it that other tools take as an argument: for what is too long to
      read, and for what the model should not see. From tacit's classified
      values. Medium. It settles the item on long answers under step 2. Done:
      `lib/kept.skep`, `unseen` and `seen` of a tool. Left:
    - [ ] the mark follows what tools answer and not what they write: a
          note in a memory, a file, a slot another tool reads
    - [ ] a shelf keeps everything for as long as its conversation lasts
- [x] 3. **Code as what a model does.** One piece of Skep code over the
      objects handed to it, in place of a call at a time. From Quasar and
      tacit. Medium. Done: `coding` of an agent, `lib/code.skep`. It was to
      need an object that stands before another and passes on what is
      offered; it works on the tools instead, from a vat of its own. For
      it a turn can wait (`aVat pause`) and a turn that takes too much
      memory is stopped. Left:
    - [ ] what code called is not in the conversation, only the code and
          what it came to: a task could keep a list of the calls
    - [ ] several calls of one piece of code at the same time: each is
          waited for before the next, also when they go to different vats
    - [ ] a piece of code that proved useful, kept as a tool
- [x] 4. **Asking a person once.** What waits for a yes at one moment is put
      in one question. From Quasar. Small. Done: `lib/gate.skep`. Left:
    - [ ] a yes that holds for later calls like it, and what "like it" is
    - [ ] a question to whoever is at the prompt, whose terminal it is
- [x] 5. **An error has a kind**, a symbol beside its text, for programs that
      catch one sort and not another. From Zero's stable codes. Small. Done:
      `error:kind:`, `on:do:`, `e kind`; the list is in
      `kernel/error.skep`.
- [ ] 6. **A method known by a hash of its parts**, for the package format and
      for environments that send each other code. From Unison and Jacquard.
      With L3 and packages, not before.

And one to keep in mind:

- [x] For L3: bytes from another environment are checked before they become
      objects, as Goose's `from_bytes` does: every length, tag and link.

Not for Skep: Goose's memory without a heap (it needs static types and the
whole program compiled at once, and has no closures that outlive their
caller), static effects and proofs, syntax made to use few tokens, and
source kept as a graph with no text.

## M0: one vat, a REPL — done

- [x] Tagged 64-bit values, heap objects, maps
- [x] Per-vat copying collector, heap growth, `become`
- [x] Slot objects with constant, assignable and parent slots
- [x] Message lookup with delegation and a root fallback
- [x] Stackless bytecode interpreter with heap-allocated contexts
- [x] Fuel: run in slices, resume exactly
- [x] Blocks, closures, non-local return
- [x] Bootstrap compiler in C
- [x] Kernel in Skep: numbers, strings, symbols, arrays, booleans, blocks
- [x] REPL and file runner
- [x] Test suite run three ways, plus ASan and UBSan

## M0.5: a faster interpreter — done

- [x] Fuel counted at safepoints (sends and backward jumps) only
- [x] Inline cache at every send site, checked by epoch, key and parent
- [x] Methods that wrap one primitive run without a context
- [x] Conditionals and loops with literal blocks compiled to jumps
- [x] Benchmarks in `bench/`, with Python and Lua versions of each, and
      since 30 December 2026 JavaScript ones, timed with Node's compiler
      and without
- [x] Survey of current VM research in `RESEARCH.md`

## M1: synthesised methods — done

- [x] Host ports: an unforgeable handle; asking one suspends the vat until
      the host replies (`SKEP_WAIT`)
- [x] `notUnderstood:with:` and `unwritten:with:` hooks at the send
- [x] `perform:with:`
- [x] The compiler callable at run time, restricted to method definitions
      with no primitives
- [x] Mirrors: slot names and kinds, method source, intent, origin, status
- [x] Declared methods: `selector = ? 'description'`
- [x] Open agents, with a misspelling check before anything is written
- [x] Synthesiser in Skep (`lib/agent.skep`): request, check, retry, install on
      probation, memory of accepted replies
- [x] Command-line host: `--driver`, `--record`, `--replay`,
      `--show-requests`; `tools/driver.skep` for OpenAI-compatible
      servers (a Python program until it could be a Skep one)
- [x] `make live`: three programs whose methods a real model writes, with
      fixed expected output, and reference replies so `make test` can
      check them offline
- [x] `onError:`, with an error object whose `summary` leaves out values
- [x] The first call of a written method is a trial; an error is sent back
      to the model and the method is taken out again
- [x] REPL: `exit`, history with the arrow keys, editing within the line
- [x] REPL: statements over several lines, pasted text run as a whole,
      typing ahead is kept
- [x] `target addSlot: slot` to add one slot to an object; `new` as
      `clone` then `initialize`
- [x] A method answers only what it says: one expression, or `^`, and
      otherwise nil; an eventual send without `^` is a tell
- [x] `docs/LANGUAGE.md`, a tutorial
- [x] Cascades (`a foo; bar`)
- [ ] From E, with `freeze`: guards on what a method takes and answers,
      and objects declared to cross between vats as copies
- [ ] Run `make live` against more models and tune the primer in the driver.
      As of 29 December 2026, with four programs (the fourth has a
      message passed on, a rewrite with a check and a send to another
      vat), all pass on: `xai.grok-4.3`, `xai.grok-4.7`,
      `google.gemini-2.5-flash` (a gateway); and through OpenRouter
      `anthropic/claude-haiku-5.5`, `anthropic/claude-sonnet-5.6`,
      `deepseek/deepseek-v4.1-flash-1214`, `mistralai/mistral-5-nano`
      and `qwen/qwen4-35b-a3b`, a small open model. Six replies in some
      forty runs were sent back, each put right at the next: a second
      pair of parentheses round the body; `a and: b` with no block
      (any object answers itself to `value` now, as in Smalltalk);
      `example:` after the body, or spelt `examples:`, on a method that
      needed neither (the compilers say what is wrong, and the primer
      says when to write one); quotes doubled inside a reply;
      temporaries declared late. Rerun after those changes, the same
      day: nothing sent back by `qwen/qwen4-35b-a3b`,
      `anthropic/claude-haiku-5.5`, `anthropic/claude-sonnet-5.6` or
      `xai.grok-4.3`, and all three of the first wrote `vend:` as the
      message passed on to `sell:`. `google.gemini-2.5-flash` still
      declares a temporary after its first statements, once a run, and
      puts it right when told
- [x] Examples in a declaration (`example: (double: 3) = 6`), shown to the
      model and run on a copy of the agent before a reply is kept
- [ ] Decide what probation restricts (open decision 10)

## Reflection

What Skep code can see of the running system, and what it cannot yet.

- [x] Objects: slots, kinds, parents (`traits mirror`)
- [x] Methods: source, description, examples, origin, status
- [x] Compiling at run time; `perform:with:`; the hooks for messages that
      are not understood or not yet written
- [x] Errors as objects: message, summary, trace as text
- [x] Defining and removing slots through a mirror, from source (`define:`,
      `drop:`), also in another vat (`aVat traits`)
- [x] A failed turn as its contexts: receiver, selector, source, variables
      (`aVat halted`, `traits context`)
- [x] Going on from one: `retry`, `proceed:`, `restart:`, `return:from:`,
      `terminate`; `halt`
- [x] Stepping a halted turn: into, over, out, as depths chosen in Skep
- [x] A context as the VM has it: pc, depth, code, literals, stack; the
      VM's instruction set (`_Opcodes`)
- [x] Where a value's behaviour comes from: `mirror behaviour`,
      `mirror holderOf:`
- [x] What a context is at in its text (`lib/place.skep`)
- [ ] Evaluating an expression in a context; breakpoints
- [ ] Who is waiting for a halted turn's outcome (the VM knows; Skep code
      cannot ask)
- [x] Refusing a message from its handler (`refuse:with:`)
- [x] What runs a program's text: the runner and its reader are objects
      in two vats that `environment vats` shows, and the text is `environment
      text`
- [x] The methods beneath a statement: `wholeTrace` of an error and of
      a kept turn, `wholeStack` of a kept turn
- [ ] That a context is handling a message for the VM, and which (the VM
      notes it in the context; Skep code cannot ask)
- [ ] `super`, or Self's resend: a method cannot yet call the one it
      overrides, so a handler passes a message on by refusing it
- [x] Saving the environment, as a message to an object the top level is handed
      (`environment save:`), which also says whether this is the saved image
      going on
- [ ] What a vat is besides its objects (the record `src/snap.c` writes):
      a vat object shows its state, limits, supervisor, counts, what it
      is doing and which port it waits for (`doing`, `waitingOn`); the
      stepping state, and an error answer not yet raised, can be seen
      only in C
- [x] A vat copied as it stands (`fork`, `fork:`): the copy is a vat
      and is seen as one
- [x] The prompt, as objects: `prompter` at the top level (its
      evaluator, its terminal's vat, `history`), the terminal's vat among
      `traits environment vats`, the line editor and its history
- [x] A halted turn's stack and trace end at the statement that was
      entered; `wholeStack` has what ran the statement beneath it
- [ ] Which vat a copy was copied from: nothing records it
- [ ] Loading an image from Skep code, and the images there are as
      objects
- [ ] The journal as objects: its entries, where the environment is in it, and
      starting and stopping one, from Skep code through a port
- [ ] `thisContext`: the running method as an object
- [x] Vats as objects: what one is doing, its queue, its memory, its
      exports; stopping and ending one
- [ ] Promises as objects for inspection: who is waiting on one
- [x] The environment: the vats it holds (`traits environment vats`)
- [x] Whether a vat may change the built-in objects, and whether it has
      taken its own copy of them yet (`isOwning`, `isSharing`)
- [x] What an object can be asked, from the object itself and so from
      another vat (`offers`)
- [x] How a method is called, with its arguments' names
      (`signatureOf:`); whether it only passes its message on, and to
      what (`passOnOf:`, `passesOnAsIs:`); the methods of an object
      with an example that does not hold (`failing`)
- [ ] The fuel a turn has used so far, which would be a measure of what
      a block costs that every run agrees on (only C sees it: it is a
      local of the interpreter's between slices)
- [x] How many attempts a vat is in (`aVat attempts`)
- [ ] The attempts a vat is in, as objects: the ports each named, where
      each began, and what the vat has sent that is held until the
      outermost is kept (only C sees these)
- [ ] The scheduler's order, and the arguments of queued messages
- [ ] The threads: how many there are, which vats each holds, the two
      rings of vats that are ready and which a vat is in, and what a vat
      has sent that waits for its slice to end (only C sees these)
- [x] Finding things: who implements a selector, who sends it
      (`implementorsOf:`, `sendersOf:`, `lib/find.skep`)
- [x] The compiler written in Skep (`traits compiler`), and the VM's
      primitives and instructions by name (`mirror primitives`,
      `mirror instructions`)
- [ ] What the compiler knows while it reads (its functions, their
      literals and names) is in objects, but private to one compilation

## Libraries

- [x] Dates and times (`lib/time.skep`); the clock as a port
- [x] Smalltalk's names as wrappers (`lib/smalltalk.skep`)
- [ ] Time zones by name; durations as values; a clock that only counts
      forward, for measuring
- [x] The kernel's source text is not in the heap: a method refers to
      it where it lies in the binary. Inline caches are made at a
      method's first send. A fresh vat has 125 KB in use, where it had
      209.
- [x] Vats started after the first share the libraries: they neither
      hold them nor copy them when collecting
- [x] The first vat, and any vat that may change the built-in objects,
      shares them until it first changes one, and takes its copy then
      (`vat_take_copy`; `isSharing`). A program that changes none never
      holds or copies them: the first vat starts with 6 KB in use where
      it had 216
- [ ] A vat that has taken its copy still copies it at every
      collection. A part of its heap that stays put would end that
- [ ] The method object is 16 words; four of them are small numbers that
      fit in one, and four more are nil for almost every method.
- [ ] Strings: `do:` (arrays have `,` `indexOf:`
      `reversed` with the collections library)

## Out of C

The aim is a small VM, with the language and its environment written in
Skep and loaded by a bootstrap that does as little as possible. Three
words, used as Smalltalk uses them: the kernel is the Skep code that
defines the built-in objects (the files of `kernel/`); the bootstrap is what
makes an environment from it; the VM is the C underneath. What is in C today,
and where it belongs:

Stays in the VM
- Memory and the collector (`heap.c`), the interpreter (`interp.c`),
  objects, strings and lookup (`object.c`)
- Values as bytes between heaps (`wire.c`)
- Mailboxes and switching turns; keeping a failed turn and putting it
  back (`environment.c`, `debug.c`)
- Primitives for arithmetic, strings and arrays, and those that show the
  VM's state

Moves into Skep. Decided 29 December 2026: the next four are done
after the collections and before the agent library, in this order, each
kept only if `make bench-against` shows it costs nothing that matters:
the `-e` and file runner (done); code compiled at run time through the
Skep compiler (done); promises out of `environment.c` (built, measured, and
left in C: below); the text of traces and of the journal's listing, and
primitives that are only conveniences.
- [x] Starting is loading an image, which the build makes.
- [x] A file and `-e` are run by the environment (`kernel/runner.skep`), with
      the compiler in Skep, which is now part of the kernel
      (`kernel/compiler.skep`). The host's statement loop, its printing
      of results and its account of kept statements are gone from
      `main.c` and from the embedding API (`skep_begin_print`,
      `skep_describe_result`, `skep_result_text`, `skep_halt_on_error`
      and its two questions). A file is trusted as before, through
      `_MethodFromTrusted:` and an object the host hands the runner.
      What this did and did not do, measured on the day:
  - The C did not get smaller: 15,777 lines before, 15,792 after. What
    left (some 110 lines) is about what came in: the trusted way of
    making a method, five things the environment port is asked, and
    `_ParseSlots:` for the tests. The compiler in C is what was large,
    and it went two days later
  - What it did: one compiler runs every program, the prompt and what
    a model writes, where there were two and the one in Skep ran
    little. Running the suite through it found two mistakes at once
    (`SPEC.md`, The compiler in Skep)
  - `make test` went from 152 s to 265 s on the machine it was measured
    on. All of that is the suite's mode that collects on every
    allocation, in which the reader's vat compiles every statement of
    every test (one pass over `tests/*.skep`: 21 s before, 49 s after;
    the other two modes did not move)
  - A program starts 0.1 to 0.2 ms later (2.2 to 2.4 ms from start to
    exit), and pays about 1.2 microseconds a character to be compiled,
    where C took 0.14: 1 ms for the benchmarks, which are short, and
    0.12 s for a program of 100,000 characters. No benchmark moved by
    more than the machine's noise (`bench/results-2026-12-29.txt`)
  - What a program can see of the runner is listed in `SPEC.md` (How a
    file is run): a vat 1, one export, `doing`, 15 of fuel to a
    statement under a limit on the first vat
  - [ ] The runner's turns count against a limit the program puts on
        its first vat. Under about 40 of fuel to a turn no statement
        gets as far as running, and under a few hundred a failure is
        told of only as far as the limit lets it be; the status says
        that it failed all the same. When the host ran statements none
        of this was the first vat's to pay
  - [x] The suite has its time back, and more: `make test` takes
        130 s on the machine where it took 265 s, and 152 s before the
        runner.
        Two things did it. A vat can say that it is spared collecting
        at every allocation (`aVat spare:`, saved with the environment), and
        the reader says so of its own. And that mode no longer covers
        the making of the built-in objects, which every start of the
        first-stage program did at some 0.4 s a time; `--gc-stress-boot`
        asks for it, and the suite does that once for each build
  - [ ] The prompt's evaluator (`lib/serve.skep`) and the runner are two
        objects that do nearly the same. The evaluator still compiles in
        the vat that is spoken to; it should hand that to the terminal's
        vat as the runner hands it to the reader, and the two should be
        one
  - [x] `_ParseMethods:` and `_ParseSlots:` are gone with the compiler
        in C, which they were the door to
- [x] The prompt: the line editor, the loop, what is said of a
      statement that fails, and the asker's end of a served environment. In C
      it was some 650 lines of `main.c`; what the host does for it now
      is hand over keys and say when the environment has settled. What a
      person sees is the same, byte for byte, in the sessions of
      `tests/prompt/`, which were recorded from the C prompt. Left
      over, and noted so that it is not taken for done:
  - [x] `-e` and a file are run by the environment too (above)
  - [x] the Skep compiler took about 1.2 microseconds a character, nine
        times the C one; it takes 0.4 to 0.9 now, and
        `bench/compile.skep` times it
  - [ ] `--serve` still looks in C whether the path is taken already
        (`ask_open`), because it is C that unlinks the path afterwards
  - [ ] what other vats print while a line is being edited is printed
        over it; the editor could be told to draw the line again
  - [ ] the prompt waits for the whole environment to settle before it shows
        an answer, as the C prompt did by never returning sooner. With a
        vat that never rests it waits for ever. A limit on the wait,
        for a terminal, would let such an environment be spoken to
  - [ ] a kernel-only build has no prompt and says so. It has the
        compiler now; what the prompt still needs of the libraries is
        streams, the console and the line editor
- [x] The compiler (`compile.c`, the largest file, gone since 31 December
      2026). It was a bootstrap compiler by intent. A compiler in Skep needed
      the environment to be saved and loaded first, which it now is, so that
      the system starts from an environment and not from source. The steps,
      after "Bootstrapping a Smalltalk" (Casaccio and others, 2011; see
      `SPEC.md`, Defining Skep in itself):
  - [x] The kernel by itself: it builds and runs with no library after
        it (`make LIBS=`), and `make test` runs on that program every
        test that is not about a library. Agents and the synthesiser
        turned out to be a library (`lib/agent.skep`): nothing in the
        kernel refers to them
  - [x] The kernel in several files, one for each kind of object
        (`kernel/`), and the order they need written down once, in the
        Makefile
  - [x] The host offers `clock` only where `lib/time.skep` is built in
        (`kernel/host.skep`)
  - [x] A verifier in C for methods the VM did not compile itself
        (`src/verify.c`), with a switch to turn it off. `--verify` holds
        the C compiler to it, and the suite runs so in one of its modes
  - [x] A method as parts Skep code can read (code, literals, the code
        of its blocks, maps) and put together again into a method, which
        the verifier checks (`src/parts.c`; `partsOf:`, `methodFrom:`,
        `listingOf:` on a mirror). Every method in the environment that names
        no primitive comes back the same; methods with their bytes
        changed are refused or run without harm
  - [x] Making a method that names a primitive from parts, for whoever
        holds the right to (`_MethodFromTrusted:`, which only code that
        names primitives can ask for; a file's runner is handed an
        object that does). The bootstrap in Skep needs it
  - [ ] The mutation test with backward jumps, run under a fuel limit
  - [x] A compiler in Skep, in the environment, written in what the C compiler
        can compile (`lib/compiler.skep`, `traits compiler`). Of every
        method in the environment it makes what the C compiler made, part for
        part, and of damaged text the same methods or the same refusal.
        It answers parts; that a method made at run time cannot name a
        primitive (invariant 6) stays with the VM, where parts become a
        method, and the compiler has nothing to guard
  - [x] Code compiled at run time goes through it: the prompt, a served
        environment, files and `-e`, and agents' methods and examples
        (`parse:`, in place of `_ParseMethods:`)
  - [x] It compiles a statement at the top level (`statement:from:`),
        which a served environment now runs on
  - [x] A way to compare what it makes of a statement with what the C
        compiler makes of it: the kernel's own statements, by the boot
        image they give
  - [x] It keeps the tokens it has read, and where each bracket closes
  - [x] `_ParseMethods:` and the C compiler's run-time mode leave the
        VM, with the rest of it
  - [x] The fixed point: the kernel compiled by the Skep compiler
        (`tools/kernel.skep`) gives the same boot image byte for byte,
        and compiles itself to the same again (`make test`)
  - [x] The bootstrap in Skep: that program writes the parts of every
        statement, and `src/load.c` makes the built-in objects of them
  - [x] Whether the C compiler goes altogether: it went. A build starts
        from a compiled kernel somebody made earlier, which is what the
        paper warns against. It is text, the suite checks that what comes
        of it makes itself again, and the last system with the C compiler
        writes the same seed byte for byte
  - [ ] The seed is 214 KB and changes wholly when it is made anew. If
        that comes to be often, the repository will feel it
- [x] Promises: decided 30 December 2026 that they stay in C. They were
      built in Skep and measured first, and that build is kept as a
      proof of concept on the branch `promises-in-skep` (7ede6f2):
      `settle:with:` and `when:broken:` in `kernel/promise.skep`, run
      by the VM in a turn of its own for each promise that is to be
      settled, with the queue, the mailbox, the ids other vats wait
      under and the wire left in C behind twelve primitives. It passes
      `make test`, `make san` and `make tsan`. Against 3610db5, fifteen
      runs: `asks` 0.070 s to 0.116 s in the middle, +64.6% (on the M5,
      0.060 s to 0.088 s, +47.3%), and no other benchmark outside the
      noise on either machine, none of them waiting on a promise; 143 bytecodes and 656 bytes more to a round trip. The C
      grew by 120 lines, since what left is smaller than what Skep code
      needs in order to do the same. So it costs on the path agents
      will use most and makes the VM larger: both of the reasons
      against, and neither of the reasons for
  - [ ] What is still wanted there is to see, not to move: who waits on
        a promise, and for what (the reflection list)
- [ ] Who is told of an error nobody took (the supervisor rule, in
      `environment.c`)
- [x] What happens to a message nobody answers: the default is Skep code
      (`lib/smalltalk.skep`) on top of one mechanism, refusing
- [x] What the debugger does: into, over and out, what a context is about
      to do, and what the prompt shows when a turn is kept (kernel)
- [x] Asking a model for a method, and checking what comes back
      (`lib/agent.skep`)

## M2: many vats

- [x] Several vats in one environment, each with its own heap
- [x] `traits vat spawn:`: a vat started from a copy of an object
- [x] Far references and export tables
- [x] Eventual send `<-`, promises, `whenResolved:` and `whenBroken:`,
      messages to promises passed on to the answer
- [x] Values cross between vats as bytes (`src/wire.c`)
- [x] A scheduler on one thread, a turn at a time, in an order that does
      not depend on fuel or collection
- [x] A vat waiting for a port does not hold up the others
- [x] Later vats start from a copy of the first one's memory
- [x] Benchmarks `ring` and `asks`, with Python and Lua versions
- [x] Scheduler: a pool of threads, one vat on at most one thread
      (`SPEC.md`, section 8, Threads):
  - [x] The host lends a lock, a way to wait and be woken, and helper
        threads (`SkepHost`); the command-line host keeps a pool
        (`--threads N`, one by default, and then nothing changes)
  - [x] A threaded scheduler beside the present one: a thread holds a
        vat for a slice of fuel; one lock for the table of vats and the
        mailboxes, never held while Skep code runs
  - [x] What a vat sends is delivered when its slice ends; looking at
        another vat waits until nobody holds it
  - [x] `make tsan`: programs whose answer does not depend on order, on
        several threads under the thread sanitizer (`tests/threads`); a
        benchmark of the same work in several vats (`bench/spread`)
  - [x] A journal on several threads: the order in which vats took,
        looked and gave, under the lock, as entries; a rerun on as many
        threads, each waiting for its turn at those moments only
        (`tests/journal/race`)
  - [x] Vats with queues of short turns spread over threads; vats that
        talk taken first and several at once, so that they do not wait
        behind vats that compute; a call's fuel no longer shared out
        between the threads. `bench/threads.skep` times every program of
        many vats on one thread and on several
  - [ ] Vats that only pass short messages to one another gain nothing
        from threads, and lose a tenth to a fifth: every hop takes the
        one lock. A lock for each mailbox, or mailboxes without locks,
        needs more from the host than C99 gives the core
  - [ ] The suite's own programs on several threads: their expected
        output depends on the order of turns, so only `tests/threads` is
        run that way
- [x] The built-in objects shared between vats and never changed; a vat
      that wants its own asks for them (`startOwning:`)
- [x] Inline caches kept per vat for shared methods, and found through
      the context
- [ ] `freeze` for Skep code's own objects, and sharing those
- [ ] One trait owned by a vat with the rest shared (needs lineages, M4)
- [x] Limits: fuel for a turn, memory for a vat
- [x] Vats as objects: `start:`, `current`, `traits environment vats`; state,
      queue and memory; `stop`, `resume`, `end`
- [x] Supervisors: an error nobody took is sent to the vat's supervisor as
      `failed:in:`, or to the host
- [x] Telling a supervisor when a vat it supervises ends (`ended:`)
- [x] Giving up exports no vat refers to any more, by counting
- [ ] The same for rings: objects in two vats that refer to each other
- [x] Promises Skep code can make and settle itself (`traits resolver`)

## M3: persistence

- [x] The built-in objects written out and read back: the program starts
      from a boot image made when it is built
- [x] A vat as bytes that depend only on its state: collected, then
      written with every pointer at a fixed address
- [x] The whole running environment saved to a file and loaded: `environment
      save:`, `--save`, `--load` (`src/snap.c`). Turns that wait, that are
      halted or were stopped go on in the loaded environment
- [ ] A test of saving at a stop for fuel in the middle of a turn (needs
      a host that saves there)
- [ ] Starting straight from a saved image, without making a main vat
      first
- [x] A journal of what enters the environment from outside: statements,
      answers of ports, ports added (`src/journal.c`, `--journal`). Each
      entry names its vat and is placed by the fuel used before it
- [x] Replay from a new environment or from one saved part of the way, checked
      by comparing saved files (`--rerun`, `--until`, `--show-journal`).
      The same command goes on after the program stopped without warning
- [x] The collector runs at the same moments in a replay: a vat's space
      is sized from what is alive when it is saved, loaded or checked
- [ ] Dropping the entries a saved image has made unnecessary
- [ ] Stopping a rerun at a count of fuel, inside a turn; stepping back
- [ ] A check that a replay under other collector settings gives the same
      answers, where it cannot give the same bytes
- [ ] With threads: the order of turns as an entry. Threads come right
      after the compiler in Skep (decided December 2026)
- [ ] An environment that outlives a change of the kernel (with lineages, M4)

## The living system

Decided, December 2026: this is what Skep is for, and the order it is
built in. A Smalltalk is a system you are inside of whenever you open the
editor; GNU Smalltalk, which reads files and stops, is not that, and
Skep as it stands is used like GNU Smalltalk though it is built like the
other kind. The steps, each of which leaves something that can be used:

### L1: an environment that stays up, and an editor inside it

- [x] `skep --serve PATH`: one process that holds one environment and is not
      restarted; with `--journal` nothing it was told is lost. `skep
      --ask PATH` is the other end: a statement, a file, or a prompt
- [x] One request, `eval`, over a socket of this machine's: the answer
      is what the prompt would have shown. Inspecting, defining a method
      and looking at kept turns are Skep code, asked for by evaluating
      it (`SPEC.md`, "An environment that stays up")
- [x] Vats that wait for sockets of their own go on between requests
- [x] The serve loop in Skep, on `sockets` (`lib/serve.skep`): a vat at
      the door, a vat for each asker, and an evaluator; a request is
      answered when its statements have run, and the environment goes on
- [x] For it: a top-level statement compiled by the compiler in Skep
      (`statement:from:`, `run:in:`), where a vat's printing goes as
      something Skep code sets (`traits mirror output:`), streams
      (`lib/stream.skep`), `environment exit`
- [x] A statement that fails in a served environment kept for the debugger, as
      at the prompt: each statement has a turn of its own
      (`evaluateInTurns:`), the next asker finds the failed one as
      `debug`, and `debug retry` shows what the statement would have
      shown. The seven newest are kept. No change to the VM
- [ ] The evaluator's own methods are in a kept statement's stack; a
      kept turn says nothing of who asked or when
- [x] A served environment that is kept in a journal answers while its vats
      compute: on one thread a turn is set down after a slice of fuel,
      and a vat that asks a port is answered when its go comes round
      (`SPEC.md`, "Order"). `fib: 32` under way, 0.85 s: askers answered
      in 0.009 s
- [x] A file port, and what a program is told on its command line
      (see L2)
- [ ] Next here: what is under "Code that hardens", and the libraries
      for agents
- [x] `--ask` as a Skep program on `traits asker`: `traits prompt
      ask:in:`, `ask:eval:in:`, `ask:file:in:` and `stop:in:`
      (`lib/prompt.skep`). The host makes the statement and runs it; the
      asker's side of the socket is no longer in C
- [ ] An asker can be told what vats print later; a statement that does
      not end can be stopped
- [x] The same exchange over MCP, so that an agent can be inside the
      environment too: `tools/mcp.skep`, a Skep program the agent's client
      starts, with one tool, `eval`. The side of MCP that offers tools
      is a library (`lib/mcp.skep`: a tool is an object, a line is
      answered with a line), for clients that open with `initialize`
      and for those of 2026-07-28 that name a version in every request;
      the asking is `traits asker` (`lib/serve.skep`). Tried with the
      protocol's own clients of both kinds
- [x] An asker's vat ends when its asker has gone (an environment kept one for
      each who had ever asked)
- [ ] Over MCP: answers with more shape than text, made by an object in
      the environment; the tutorial as a resource; a call that can be stopped
- [ ] The VS Code extension attaches: saving a method changes the object
      that is running; a statement is evaluated where the cursor is; a
      halted turn is shown with its contexts
- [x] The compiler in Skep is what compiles there (it can name no
      primitive, which is right for code that arrives from outside), and
      it has learned to compile a statement
- [x] Work written out as source: an object's methods to a file, and
      back (`asSource`, packages). The kernel's files stay its definition
- [x] The editor, in Skep, in a browser: outlines of objects in every
      vat, methods changed where they stand, a workspace, and a list of
      changes that can be put back (`editor open`; `SPEC.md`, "The
      editor")
- [x] Halted turns of every vat on its page: contexts, variables, a method
      mended and started again, stepping
- [x] Who has a message and who sends it, in every vat
- [x] What was changed in a package saved into its files, reverted,
      or the files reloaded, from the page
- [x] Smalltalk's commands and their keys: do it, print it, inspect it,
      debug it, accept
- [x] Filing out and in: an object, a method, the whole top level, the list
      of changes (`lib/filing.skep`)
- [x] The message a turn is at, marked in the text of each context
- [x] `editor open` has the machine's browser open it
- [x] Front ends of programs on the page (`editor show:as:`, `traits panel`),
      made of data: fields, lists, buttons, progress, tables
- [x] Saving the environment and shutting it down, from the page
- [x] A demo that is one: a benchmark of models, run by a crew
      (`demos/benchmark`), and a page of sessions to try (`docs/TOUR.md`)
- [ ] The demo run against more servers than it was written with; a picture of it
      in the README
- [ ] And after: an outline of an environment over a link; the same outlines at
      the terminal, and in a chat (MCP Apps); names completed as they are
      typed; more than one person

### L2: the world outside as objects

Everything outside comes in as a port the host hands to the top level,
as the clock does: an object that must be held to be used, whose answers
a journal records.

- [x] Files and directories: `files` reads and writes a file whole,
      lists, renames, removes; `files in: aPath` is one directory and
      nothing outside it, by name
- [ ] Files that keep to a directory whatever links are in it (the host
      must do it); a file read or written in pieces; watching for change
- [x] What a program is told: `console arguments`, `console program`,
      `console folder`; `environment exit: status`
- [ ] The environment as something asked for (tools read it by running
      `printf`)
- [ ] Timers, and a clock that only counts forward
- [x] A command of the machine's run and waited for: `processes run:`
      answers its status, its output and how long it took (`lib/os.skep`)
- [x] Processes of the operating system: started, written to, read from
      (`processes start:`). The model's driver is not yet one of these
- [x] Sockets: `sockets` listens and connects, over TCP or at a path; a
      vat that accepts or reads and finds nothing waits by itself and
      the others run (`lib/net.skep`; `SPEC.md`, "Sockets")
- [ ] The rest that still stops the whole environment while it lasts: the
      console read without a terminal, a command that is running, making a
      connection
- [x] A write to a slow reader stops only the vat that writes
- [x] The prompt watching the environment's sockets while it waits for a line
- [ ] A listener or connection that can be used and not looked into: it
      holds the whole socket port in a slot (needs facets, with `freeze`)
- [x] A command given a text to read (`processes run:input:`), and the
      program's own standard input a line at a time (`console readLine`)
- [ ] The threads the environment runs on, and which vat each holds
- [ ] Who is speaking to a served environment (`--serve`): the host knows, the
      environment does not
- [ ] The sockets that are open, and which vat waits for which: the host
      has a table, and Skep code has only the numbers it was given
- [x] HTTP, in Skep, on the socket port: asking (`lib/http.skep`)
- [x] HTTP: serving it (`lib/web.skep`), and with it an environment's tools at
      a web address (`lib/mcpsite.skep`). Left: files of a directory; the
      tools of `tools/mcp.skep` (evaluating) at an address, which would
      need a key
- [ ] Looking up a machine's name (`getaddrinfo`) still holds up every vat.
      Connecting does not any more. It needs a thread of the host's, or a
      resolver in Skep on a socket for datagrams, which there is none of

### Tools in Skep

The repository's own tools are to be Skep programs, run by `build/skep`
with `processes`. No Python is to be left but what Skep is timed against.

- [x] `bench/threads.skep`: every program of many vats on one thread and
      on several
- [x] `bench/run.skep`: Skep against Python and Lua, in place of
      `bench/run.sh`
- [x] `tests/run_threads.skep`, in place of `tests/threads.sh`: the
      first test runner that is a Skep program. It is run by the
      program it tests
- [x] `tests/run_tests.skep`, in place of `tests/run.sh`: the whole
      suite, with `--update` and `--kernel`. It counts the runs the
      script counted, and was tried on a copy of the tests with things
      broken in it
- [x] `tests/run_serve.skep` and `tests/run_live.skep`, in place of the
      two `run.sh`. The served environment is a command the shell is told to
      start and not wait for; the live runner prints what the script
      printed against a stand-in for the endpoint, and has not been run
      against a real one
- [x] The two stand-ins in `tests/driver/`, for a model and for an
      endpoint. No shell script is left
- [ ] A command started and not waited for, as an object: the served
      environment's test has the shell do it with `&` and looks at `ps`
- [x] `tools/driver.skep`, which answers the `model` port from a chat
      endpoint, in place of the Python driver: frames read with
      `console`, JSON from `lib/json.skep`, and `curl` run as a command
      for HTTPS. Its primer is the Python one's, byte for byte, and
      `make live` passes with it (arith, state and text, December 2026)
- [x] `tools/mcp.skep`, an MCP server for a served environment (see L1)
- [x] `tests/editor.skep`: the line editor given its keys by an object,
      with no terminal, now that the editor is Skep code
- [ ] `tests/repl/keys.py`, which types at the line editor through a
      pseudo-terminal: it waits for a way to hold one from Skep
- [ ] `tools/embed.c` stays C: it runs before there is a `skep`

### L3: environments that talk to each other

The same far references and the same `<-`, between two environments. Nothing
new to write in a program.

- [x] A wire format with a version, that two builds can both read
      (`lib/wire.skep`; `skep link 1`)
- [x] A connection between two environments over the socket port. A far
      reference does not name an environment: it leads to a stand-in in the vat
      that has the connection (`lib/links.skep`)
- [x] References that cannot be guessed: an address ends in a secret, and
      outlasts a connection; within one only what was given can be named
- [x] A lost connection breaks the promises that were waiting on it
      (`#lost`)
- [x] The journal's entries for what arrives from another environment: they are
      a port's answers, as they were
- [x] What comes from another environment is checked before it becomes objects
- [ ] A message to a promise sent ahead to where it will be settled
      (pipelining), which saves a round trip for each. Medium
- [ ] Two environments introduced by a third talk without it. Medium: an
      address made for the one that is to come
- [ ] A link that is opened again by itself, for a reference that is to
      last. Small, once it is decided what becomes of messages on their way
- [ ] What was let go of over a link where nothing is said is held until
      something is. Small: it wants a timer
- [x] An agent in one environment and its tools in another: it is handed the
      far reference, and nothing had to be written (`tests/links_agent.skep`)
- [ ] The same with a real model, in `tests/live`
- [x] Tried with a real `ssh`, both ways (`ssh -W` under `open:over:`, and
      `ssh -L`), against a server on the same machine
- [x] Encrypted, always, with the door's key in the address
      (`lib/noise.skep`, `src/crypt.c`; `SPEC.md`, "Links between
      environments")
- [ ] The two ends of a link could know each other by key, and not only the
      door: a published object that is told who asks. Small in the
      handshake (Noise's IK or XK), and to be decided what it is for
- [ ] Tried between two machines

### L4: libraries

A library is Skep code that can name no primitive, so it can do only
what the objects it is handed let it do. That is to make it safe to take one
from somebody else, and does not yet, since `traits` leads to every vat (1 and 2
at the top of this page).

- [ ] Agents first, on what `lib/agent.skep` has. Five steps, in this
      order (decided 30 December 2026), each with its tests, and a
      program in `tests/live/` where a model takes part:
  - [x] 1. Tools as objects an agent is handed, and an agent that uses
        them in a loop until it has an answer (`lib/tool.skep`,
        `lib/task.skep`; `SPEC.md`, "A task"). An object's messages
        with a reason are its tools; objects in other vats and other
        agents are handed over the same way; no change to the VM. Left:
    - [ ] a far tool offered over MCP: the server answers a line at
          once and does not wait for a promise
    - [ ] what an argument is for: a tool made from a message can say
          its kind (by its name) and no more
    - [ ] a tool's answer that is more than text (a picture)
    - [ ] an example of the method (`example:`) shown to the model with
          the tool
    - [x] waiting for several promises at once: `traits promise all:`
  - [x] 2. Conversations and memory as objects in the environment, there again
        when a saved image is loaded (`ask:in:`, a slot `conversation`,
        `lib/memory.skep`; `SPEC.md`, "A task"). Left:
    - [x] one answer of a tool can be as long as it likes, and longer
          than a model reads: it is shown in part and kept
          (`lib/kept.skep`)
    - [ ] a note does not say when it was made or by whom (it would need
          a clock handed to the memory)
    - [x] finding notes by likeness and not by a word (`lib/search.skep`):
          likeness of words. By what they mean would take a model that
          makes vectors of them, on the board or behind a port
    - [ ] what is said at the start of every task (notes, a gist)
          changes between tasks, and an endpoint that charges less for
          a beginning it has seen before then does not
  - [x] 3. Several models behind one port, chosen for each agent by name,
        with one to stand in for another (`traits model on:named:`,
        `otherwise:`; `SPEC.md`, "A task"). Left:
    - [ ] the right to use one model and not the others: who holds the
          port can ask for any name it has
    - [ ] a live test with two models at once (`make live` runs each
          program with one)
  - [x] 4. Agents in their own vats under a supervisor, with budgets
        (fuel, memory, how much is asked of a model): `lib/crew.skep`,
        `within:` of a model, `asking:` of a tool. For it the host no
        longer stands still while a model is asked, and asks up to four
        at once (`--drivers`). Left:
    - [ ] a task that can be stopped from outside, and one that is shown
          while it goes on
    - [ ] what a driver does is not seen from the environment: how many run,
          which vat waits for which, for how long
    - [ ] a budget in money
    - [ ] a budget that is far away cannot hold a synthesiser, whose
          request cannot wait for a promise
  - [x] 5. MCP as a client: an agent uses tools other programs offer
        (`lib/mcpclient.skep`), over a command that is started and spoken
        to (`processes start:`), with reads that can give up. Left:
    - [x] servers at a web address (Streamable HTTP; `lib/mcpweb.skep`): each message a POST
          that `curl` carries, an answer that may be a stream of events,
          headers that repeat part of the message, a session's number for
          the older ones, and a key or OAuth. Medium. Until then a
          program in between does it (`mcp-remote`)
    - [ ] resources and prompts of a server; what it asks of a person in
          the middle of a call (with idea 4 below)
    - [ ] several calls at once to one server: the answers have numbers,
          so a client that hands each to who asked is possible
    - [ ] a timer in Skep: a vat that is told when so much time has
          passed. Reads can give up now, and nothing else can
- [x] JSON, read and written in Skep (`lib/json.skep`); strings learn
      `lines`, `trimmed`, `startsWith:`, `endsWith:`
- [x] Collections that grow (`lib/collections.skep`): lists,
      dictionaries and sets, in Skep over arrays; dictionaries and sets
      keep the order things were put in, and find a key by `hash` and
      `=`; arrays and lists are sorted, strings have an order. The VM
      gives one thing, a number for a string's bytes. Left: an object
      with no `hash` of its own hashes as 0, so many such keys are
      compared one by one (a number kept with each object would need a
      word in it); `traits jsonObject` is still its own table, searched
      in order; the compiler keeps its own list
- [x] Integers of any size and bit by bit (`kernel/large.skep`, and
      `SPEC.md`, section 2), and strings as bytes: hexadecimal, base64,
      SHA-256 (`lib/bytes.skep`). Left: numbers written in another base
      (`16rFF`), which is new syntax
- [x] The first libraries from elsewhere, in this order (suggested 31
      December 2026): a test framework, since every port needs one (SUnit:
      done, `lib/test.skep`); a parser made of parts (PetitParser: done,
      `lib/parser.skep`); an HTTP client whose answer
      can be a stream, and with it MCP servers at a web address (done,
      `lib/http.skep`, `lib/mcpweb.skep`); searching texts, so that an
      agent finds notes by likeness (done, `lib/search.skep`)
- [x] Strings that are text and not bytes: two kinds, texts, which count
      characters, and bytes, for sockets, files, hashes and keys (SPEC,
      "Texts and bytes"). Not there: characters that are written with
      several numbers taken as one, texts brought to one form (NFC), and
      names in a program with letters beyond ASCII
- [ ] Ports of what exists, where the licence allows and with its
      notice kept (`THIRD-PARTY.md`): from other Smalltalks (collections, streams, a test
      framework), and from Python where a library is mostly logic

### L5: packages

- [x] A package is source and a description: its name and version, the
      packages it needs, and the ports it asks to be handed. Source, not
      compiled code, so that it does not depend on a build; the compiler
      in the environment compiles it on arrival
- [x] Installing one into a running environment, changing it there, writing it,
      taking in a newer one without losing what objects hold, and taking
      it out (`lib/package.skep`; `SPEC.md`, "Packages and source")
- [x] Versions that can be told apart: a number, and a fingerprint of the
      text
- [x] What a package is handed is what its description asks for and its
      user grants
- [ ] And nothing else: a package in a vat of its own (`packages start:`),
      which is what makes that true of one that means harm
- [ ] For that, and worth having anyway: `traits environment vats` answers
      every vat to whoever has `traits`, which is everybody, and who has a vat
      can end it. It should need the environment's port, as saving does. To be
      decided: programs may use it without, and the editor does
- [ ] A place to get them from: an address, or another environment over a link
- [ ] Two versions of one package side by side

## Code that hardens

What a model writes starts as a guess and should end as ordinary code:
written once, checked against something, kept with the reason it exists,
and taken back when it turns out wrong. `lib/agent.skep` has the first
of that (a method declared with an intent and examples, or one an open
agent does not understand, is written by a model, checked, installed
and remembered). Decided December 2026, in this order (`SPEC.md`, "Code
that hardens"):

- [x] Before these: a turn that fails in a served environment is kept for
      the debugger (L1). A kept turn is the account of a failure that a
      model is given to try again with
- [x] **Why, as part of the code.** Intent and examples on a method
      that was written by hand (`intentOf:put:`, `examplesOf:put:` of a
      mirror), the examples that do not hold (`failingOf:`), and why an
      object is there (a slot `intent`, which a model is told).
      `anAgent rewrite: #sel because: reason`: the same intent and
      examples, a new body, kept only if the examples hold. The MCP
      primer and the driver's say so
- [x] The same said in the source: `sell: n = ? 'why' example: ...
      ( body )`, in both compilers. The editor's grammar needed nothing
- [x] The prompt in Skep (`lib/prompt.skep`, `lib/edit.skep`): the line
      editor, history, pastes, statements over several lines, `exit`,
      kept turns and their count, all of it. The host has the terminal
      as a port (keys, the mode that hands them over, its width) and
      one thing more, `environment settled`. See "Out of C"
- [x] **Where a method came from.** `originOf:` and `statusOf:` say that
      a model wrote it and what stands behind it (`#probation` with
      examples that held, `#provisional` with none, `#approved`), and
      `recordOf:` what was noted when it was accepted: the kind of
      request, how many replies it took, why it was written again, what
      the reply that was kept passed, and the model if it was asked for
      by name. Not yet: the request itself, how often it has run
- [x] **A vat forked.** `aVat fork`, `aVat fork: x`: a copy of a vat as
      it stands, with every object it held and nothing of what it was
      doing, under the limits of the vat it came from until they are
      changed. Somewhere to try a change with the real objects, and
      either send the result back or let the copy go. The mechanism is
      the VM's (a vat's memory copied, as loading an image does); what
      is tried and what is kept is Skep code. Left: the copy can ask the
      ports the vat could (the attempt, below, says which); another vat
      is copied with the environment's lock held, collection of the copy
      included; nothing says which vat a copy came from
- [x] **A change that is undone if what was to hold does not.**
      `attempt:ensuring:otherwise:` and, to name the ports it may ask,
      `attempt:asking:ensuring:otherwise:`, of every object. In place:
      the copy of the vat is kept in the vat as the way back, and an
      undo puts the vat's whole memory back. What the vat sent inside
      is held and goes out when the attempt is kept; a port that was
      not named, and what changes another vat, are refused. One inside
      another works. The VM has three primitives (begin, undo, keep);
      when to undo and with what reason is the kernel's method. Left:
      an attempt cannot span turns (a trial that waits for another
      vat's answer is a fork); a port cannot say of itself that asking
      it changes nothing, so the clock must be named; the cost is the
      vat's memory once over for each attempt, so nothing here is
      copied only when written to
- [x] **A message understood by another name**: when a message is not
      understood, the synthesiser is shown what the receiver
      understands (`inherits:` in every request: each message its
      parents give it, as it is called, with its intent), and may answer
      with a method that passes the message on. The method is installed
      and can be read; lookup stays exact. What it is passed on as must
      be understood already, and arguments made into others need a
      reason and an example in the reply, which are tried and kept. A
      mirror says which methods only pass a message on (`passOnOf:`,
      `passesOnAsIs:`), from their instructions. Left: the example of
      such a reply is the model's own, and is all that vouches for it
      until someone approves the method; a block wrapped round an
      argument is not seen as a passing on; nothing passes a message on
      to another object (a far reference, a part), only to self
- [x] **Written again, kept only if it holds.** `anAgent rewrite: #sel
      because: reason ensuring: [ check ]`: each reply is tried in an
      attempt, against its examples, the examples of the agent's other
      methods, and the check; one that is not kept is undone whole and
      goes back with the reason. `asking:` names the ports the check
      may ask. Left: a cost that is the same in every run, to keep a
      rewrite only if it is cheaper (the fuel a turn has used is the
      interpreter's local); trying each example in an attempt of its
      own instead of on a shallow copy, which needs an undo that can
      carry more than a string back
- [x] **What an object offers**, asked across vats: `offers`, of every
      object, answers its messages as data (name, how each is called,
      intent, kind of slot), so `aFar <- offers` asks an object far
      away. It is the object's own account and may be defined
      otherwise, as in E. A synthesiser learns what an agent's far
      collaborators offer (`learn:`) and shows it in requests, and the
      primer teaches `<-`. Left: across environments it is `--ask` and the
      MCP tool until environments hold references into each other (L3); what
      was learned is as old as the asking; an example cannot yet say
      what a promise comes to, so a method that answers one is checked
      only by the call that waited; only the receiver's own slots are
      looked at for far references, not its parents'
- [x] **Provisional, then kept.** A written method with no examples it
      passed is provisional, and when it fails later the model is given
      the failure and writes it again, with the call that failed as the
      check; the caller gets the answer of the method that was kept.
      The VM's part is one thing: an error that would leave a method
      whose status is `#provisional` is offered to its receiver
      (`provisional:failedWith:because:`), which any object may define.
      Left: what the failed call changed before it failed stays (to
      undo it every call of a provisional method would have to run in
      an attempt); the object hears of the failure after the method's
      contexts are gone, so it cannot go on from where it failed as a
      debugger can; a provisional method is never promoted by use, only
      by examples or approval

Looked at and not planned:

- A lookup that asks a model which method was meant. Which method runs
  would then depend on a model at every send that misses, and a wrong
  guess is silent. The passing-on method above is the same help, given
  once and left where it can be read
- `become:` for Skep code. A method replaced in a prototype is seen at
  once by everything that inherits from it, and a turn is atomic, so
  the cases that want it are few; the VM has one for its own use
- Syntax that agents change. It is possible (a compiler is an object
  that answers parts, and the VM checks parts whoever made them), but
  each dialect is one more language to teach a model that was trained
  on none of them, and control flow here is already messages

## M4: lineages

- [ ] Named, versioned lineages of frozen traits
- [ ] Upgrade turns with a migration block
- [ ] Content-addressed frozen objects

## Later

- Polymorphic inline caches; finer invalidation than one epoch
- Quickened bytecodes for integer arithmetic and comparisons
- Constant slots in maps
- A compiled tier. `RESEARCH.md` sets out the candidates
- What other virtual machines suggest: "Ideas from other virtual machines", above
- The C core as WebAssembly, with a host in JavaScript (see "On other
  virtual machines")
- Optional type checking
- NPU and model drivers as capability objects

## On other virtual machines (looked at December 2026, for later)

S8 Smalltalk has no virtual machine of its own: its objects live in a
host language's runtime (JavaScript, Lua, Julia, Python), Smalltalk code
is translated into the host language as the system runs, host objects
and S8 objects use each other directly, and a snapshot is text. What
that buys is reach (browsers, phones, Node, every Python library) and the
host's compiler for nothing. Weighed against what Skep is:

- **Not as S8 does it, for the whole system.** A Skep method translated
  into a host function runs on the host's stack. Then a turn cannot be
  set down at a safepoint and taken up again, so there is no slicing by
  fuel, no vat saved or copied in the middle of a turn, no halted turn
  to look at as contexts, no limit on a vat's fuel or memory, and no
  rerun that executes the same instructions (invariants 4 and 5). Those
  are what the environment, the journal, the debugger and the fork stand on.
  A host's objects are also reachable by anything that runs there,
  which is ambient authority (invariant 6).
- **The VM on a host VM: yes, and nearly free.** The core is C99 with
  no dependencies and gets everything through `SkepHost` and ports, so
  it compiles to WebAssembly as it is. A host in JavaScript then gives
  it ports (a console, storage for the environment, `fetch` as sockets), and
  Skep runs in a browser, in Node and in any WebAssembly runtime with
  every invariant kept. This is the first thing to do of these
- **A host's objects as far references.** What S8 gets by living inside
  Python (its libraries for vision, audio, models) Skep can get from
  outside: a Python or JavaScript process is a foreign vat, its objects
  are far references, and what it answers enters through a port and is
  in the journal. Slower per call than S8's direct use, which does not
  matter for calls that run a model. This belongs with L4
- **The VM written in Skep and translated.** S8's reach without giving up
  the design. It is an avenue of its own now: "Skep makes its own substrate",
  below
- **Translation as a compiled tier.** A method the verifier has passed
  could be translated to host code (or to C) where it cannot be
  suspended half way: no send to a far reference, no port, no loop
  without a safepoint check. That is a compiler with the host as its
  back end, and belongs with the compiled tier under "Later"
- **Worth taking from S8 now**: an environment that starts with only what it
  needs and loads the rest when asked (the kernel-only build is a first
  step), and development from a browser against a served environment

## Skep makes its own substrate (an avenue to explore)

The aim: an environment that is handed a system on which Skep does not run
makes there what it needs to run, and moves in. Skep carries the means to make its
own VM, as it carries its compiler. What it finds on the other side, a C compiler,
a browser, a Lua, or nothing but a processor, decides which form the VM takes.

**Where the idea is from.** S8 calls it jumping
(<https://swiki.smalltalking.net/U8/537>). To reach a new host language, a running
S8 is given an encoder for it, compiles the whole system with that, and writes an
image that no longer needs the system it came from. By hand there is a short boot
section, the encoder, and wrappers for the host's libraries. Squeak's VM is
written in a part of Smalltalk that is translated to C; Klein (Self) and Bee
(Smalltalk) have the whole VM as objects of the running system.

**What is different here.** S8 has no VM: its methods become functions of the host,
and live by the host's rules. Skep cannot do that and stay what it is ("On other virtual
machines", above). So it is not the methods that are translated but the VM, once for
each kind of host. The image then runs there unchanged, with fuel, isolation,
suspended turns and replay. The price is speed where the host is itself interpreted.

**Why Skep is well placed for it**

- The VM is small, and gets everything from outside through one interface
  (`src/skep.h`): what has to be made anew for a host is the VM and its ports.
- The compiler, the prompt, the editor and the libraries are in the image. They come
  along, and nobody ports them.
- **There is an oracle.** Execution is deterministic to the byte. A VM on a new substrate is
  right when it reruns the journals of the suite and ends in the same images as the one
  in C. Other systems have tests for this; here equality can be demanded, and the first
  entry of a journal after which the two differ is found by halving
  (`--rerun FILE --until N`).
- **A model can write the part that is missing.** An unknown system is a method without a
  body: there is a description (what a port has to do, what an instruction has to do), there
  are examples that decide (the journals), and a loop that hands back what was wrong. Skep
  has that loop (`SPEC.md`, section 7). This is what S8 and Squeak did not have.

**Steps**, each of use by itself:

1. **Move, where there is a C compiler.** The sources of the VM inside the environment, and
   a library that is handed a way to run commands somewhere (a `processes`, one over ssh):
   it looks at what is there, sends the sources, builds, runs the suite, sends the image, and
   starts it. Small to medium, and no new VM. It settles what "move" means.
2. **WebAssembly.** The C core compiled once, and a host for it in JavaScript (23). One
   file that runs in every browser, in Node, and wherever there is a WebAssembly runtime.
   Medium.
3. **Low Skep.** A part of Skep that has a direct meaning in terms of words and bytes: no
   allocation but by the heap it describes, no blocks that outlive their caller, integers of
   64 bits. It is ordinary Skep, so it can be run, slowly, and debugged in the
   environment. In it first one piece of the VM that is small and has sharp tests (the verifier,
   or the reader of images), translated to C and put in the place of the C that is
   there, with the same speed. Large, and the step that decides whether the rest is worth
   doing.
4. **The VM in low Skep**, piece by piece, until the C of the core is output and not source.
   About 12,000 lines of C are to be replaced, without the host and the functions of
   Monocypher. Large. It is also the end of "Out of C".
5. **More encoders.** JavaScript or Lua for a host that has only an interpreter;
   WebAssembly as bytes, which needs no C compiler anywhere; then machine code in a file
   the system can start. From here Skep can make its VM for another machine with nothing but
   itself. Each medium once 4 is there.
6. **An unknown system.** An agent is handed a shell, or a wire, to a system nobody prepared
   for. It finds out what is there, chooses an encoder or has a model write one and the
   ports, and is judged by the journals. Research.

**What has to hold**

- **Nothing moves by itself.** A target is a capability that somebody hands over, and a move
  is asked for by who holds the environment. A program that finds systems and settles on
  them is a worm, whatever it is written in. What arrives has the ports that the
  new host gives it, and not those it had.
- **To move is not to copy.** References that others hold lead to one place. Either the old
  environment ends, or the new one is another and has no claim to them.
- An image holds its state in the clear, secrets too: it goes only over a link that is
  encrypted, and only to a host that is trusted as much as the old one.

**Open**

- An image opens only in the build that saved it. A move between VMs of one version needs them
  to count as the same build. This is the near side of environments that survive an upgrade
  (20), which comes first.
- Hosts without 64-bit integers (JavaScript) or with other floating point: what equality to
  the byte costs there.
- Machines of 32 bits, and those whose bytes are in the other order: the image is written for
  64 bits, little-endian.
- How slow an interpreter on an interpreter is. To be measured at 3, not guessed.

## Known gaps

- Errors can be caught but there is no cleanup on the way out of an
  abandoned block.
- The syntax is a placeholder. See the open decisions in `SPEC.md`.
