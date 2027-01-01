# VM research survey, December 2026

The 2025 and 2026 work on dynamic-language VMs points one way for Skep. The
interpreter with inline caches and quickening is where the large, cheap gains
are. A baseline JIT placed on top of such an interpreter has paid back
between a few percent and about two times. The research frontier is no longer
hand-written tiers but tiers derived from one definition of the language.

## Execution tiers

### Interpreter technique

A carefully built interpreter is worth several times a plain one, and most of
that comes from caching and specialisation, not from dispatch. The clearest
recent measurement is Deegen, a generator that produces an interpreter and a
baseline JIT from bytecode semantics written in C++. Its Lua interpreter runs
179% faster than PUC Lua and 31% faster than LuaJIT's hand-written assembly
interpreter across 44 benchmarks
([Xu 2026](https://doi.org/10.1145/3798246); I read the 2024 preprint of this
paper). The published abstract adds a SOM implementation, a Smalltalk-family
language, whose interpreter is reported as 4.28 to 5.82 times faster than
five existing SOM interpreters; I could not confirm that figure in the
full text I had. The techniques are the ones Self introduced, hidden classes
([Chambers 1989](https://doi.org/10.1145/74877.74884) (not read in full)) and
polymorphic inline caches
([Hölzle 1991](https://doi.org/10.1007/bfb0057013) (not read in full)),
combined with quickening
([Brunthaler 2010](https://doi.org/10.1007/978-3-642-14107-2_21) (not read in
full)) and tail-call dispatch with pinned registers.

Dispatch alone is a single-digit gain. CPython's tail-calling interpreter was
first reported as 9 to 15% faster, then put at about 5% over computed gotos
when measured with a fixed Clang, and it needs the `musttail` and
`preserve_none` attributes, which began as Clang extensions
([Ken Jin's account](https://fidget-spinner.github.io/posts/no-longer-sorry.html),
[LWN](https://lwn.net/Articles/1010905)).

Past that point, polishing the cache sequence itself stops paying. A 2025
study patched the machine code of monomorphic inline caches at run time so
that a JavaScript-to-C compiler's property reads matched what a JIT emits.
Memory reads fell by 1.5% on average and by more than 10% on some
benchmarks; run time moved by at most about 5% either way on single
benchmarks and by 0.03% on average, across three x86-64 core types
([Poirier 2025](https://doi.org/10.22152/programming-journal.org/2025/10/6)).
A cache kept as data that the processor can predict through is enough.

One preprint measures the opposite corner: a statically typed bytecode VM
that never rewrites its code, because its planned isolates will share it
across threads.
Ten compile-time specialisations cut retired instructions 2.49 times and
made the interpreter 2.81 times faster than its own baseline, and a fused
test-and-branch alone accounted for 7.1% of executed instructions
([Bhattacharya 2026](https://doi.org/10.48550/arXiv.2612.35530)). It is one
team's language measured on a laptop, so the sizes are indicative. The
constraint is the part that transfers: code shared between isolates cannot
be quickened in place.

### Baseline JITs

Copy-and-patch works, but what it buys depends on what sits underneath it.
The technique stitches machine-code templates produced at build time
([Xu 2021](https://doi.org/10.1145/3485513) (not read in full)). In
Smalltalk-family and Lua VMs it has paid well. Deegen's baseline JIT is 360%
faster than PUC Lua and within 33% of LuaJIT's optimising JIT, which by my
arithmetic is about 1.6 times its own interpreter. Druid, which generates a
baseline JIT front end for the Pharo VM from the interpreter's source, reports
2 times the interpreter on average, 5 times at best, and up to 0.7 times the
hand-written production JIT
([Palumbo 2025](https://doi.org/10.22152/programming-journal.org/2025/10/9)).
A follow-up generates several baseline designs for the same VM and reports
that doing register allocation and constant propagation by abstract
interpretation runs 10% faster on average than direct translation, with 12%
less machine code
([Palumbo 2026](https://doi.org/10.1109/cgo68049.2026.11395197) (not read in
full)).

Elsewhere the gains are smaller. A copy-and-patch JIT for GNU R, with
stencils cut from the interpreter's own instruction bodies by GCC, is 1.26
times the bytecode interpreter over 57 programs: 1.91 times on
microbenchmarks, 1.08 to 1.23 on the larger suites, and slower on four
programs. It compiles about 980 bytecodes per millisecond and runs on
x86-64 Linux only; the authors call other architectures non-trivial
([Kocourek 2025](https://doi.org/10.1145/3759548.3763370)). The closest
relative of Skep, a copy-and-patch tier for a threaded Smalltalk VM on
AArch64, reports about 5% on Fibonacci and up to 1.54 times on
dispatch-heavy microbenchmarks, held back by sends
([Mason 2026](https://doi.org/10.5281/zenodo.22658314) (not read in full)).

CPython is the cautionary case. Its copy-and-patch JIT gave no speed-up in
3.13 or 3.14 and measures 4 to 12% faster than the interpreter in 3.15,
depending on platform. The proposal to make it a supported feature set a 20%
target and was withdrawn in October 2026
([PEP 836](https://peps.python.org/pep-0836/)). My reading, which the
proposal does not state, is that CPython already had a specialising
interpreter and spends much of its time in runtime calls that a baseline JIT
does not remove.

Two limits apply to Skep directly. Deegen is x86-64 only, with ARM listed as
future work, and it is built on C++ and LLVM. And a JIT is an attack surface
when the code it compiles was written by a model; one 2026 preprint presents
a speculating JIT verified down to machine code
([Ebner 2026](https://doi.org/10.48550/arXiv.2611.28436) (not read in full)).

### Compilers derived from interpreters

The newest idea that fits Skep is specialising the interpreter ahead of time
instead of generating code at run time. Truffle's partial evaluation
([Würthinger 2017](https://doi.org/10.1145/3062341.3062381) (not read in
full)) and meta-tracing
([Bolz 2009](https://doi.org/10.1145/1565824.1565827) (not read in full))
require the interpreter to be written inside their frameworks. The weval
transform instead partially evaluates an existing C or C++ interpreter at the
compiler's intermediate representation. It made SpiderMonkey's interpreter
tier 2.17 times faster and PUC Lua 1.84 times faster, the latter with three
hours of work, and it runs in a snapshot workflow: specialisation requests
are queued, the program and its heap are snapshotted, and the new functions
are appended to the snapshot
([Fallin 2025](https://doi.org/10.1145/3729259)). It depends on inline caches
to turn dynamic behaviour into data changes. The prototype targets
WebAssembly only.

Two 2025 and 2026 papers push the same direction. ASTro partially evaluates
a tree-walking interpreter into plain C, compiles it with an ordinary C
compiler, and shares compiled fragments keyed by a hash of the subtree
([Sasada 2025](https://doi.org/10.1145/3759548.3763371) (not read in full)).
Pre-compiled templates cut Graal's partial-evaluation compile time by up to
36% ([Huemer 2026](https://doi.org/10.1109/cgo68049.2026.11395215) (not
read in full)).

On frameworks, one study found AST and bytecode interpreters roughly on par
once a meta-compiler is involved
([Larose 2023](https://doi.org/10.1145/3622808) (not read in full)). That
matters only if Skep gave up its C core.

## Actor runtime concerns

### Replay and snapshots

The actor literature supports Skep's journal-plus-snapshot plan and puts
numbers on it. For communicating event loops, the same model as Skep's vats,
replay needs only actor creation, the order in which messages were
processed, and external input; application data is recorded for I/O alone.
The measured tracing overhead averaged 10% on the Savina benchmarks, with a
range of 0 to 20%
([Aumayr 2018](https://doi.org/10.1145/3237009.3237015)). Snapshots need not
stop the world: capturing each actor's partial heap step by step, with a
snapshot every thousand requests, raised the share of slow requests in a web
application by 5.43%
([Aumayr 2019](https://doi.org/10.1145/3357390.3361019)). Both results come
from a Newspeak implementation on Truffle.

### Collection across actors

Per-actor heaps make local collection easy and leave one hard problem,
garbage cycles that span actors. Pony's Orca shares mutable data between
actors without copying and without stop-the-world pauses, using reference
counts carried by messages
([Clebsch 2017](https://doi.org/10.1145/3133896) (not read in full)). For
cycles, deferred reference listing detects groups of terminated actors from
asynchronous local snapshots sent to an aggregator, with no global pause; it
stays safe when an actor crashes but can then no longer collect what that
actor could reach
([Plyukhin 2022](https://doi.org/10.46298/lmcs-18%281:39%292022)).

Its successor removes that limit. In CRGC each actor reports counts of
messages and references to a collector on its own node, collectors exchange
updates, and each traces a shadow graph; when a node is expelled, the
survivors correct their counts from what crossed the boundary. It needs no
ordering guarantee beyond a reliable FIFO channel from an actor to its
local collector. On the Savina suite it cost 6 to 18% over no collection
outside the microbenchmarks, where weighted reference counting, which
cannot collect cycles, cost 4 to 5%
([Plyukhin 2025](https://doi.org/10.1145/3729288)). Actors that monitor
each other are not collected, and references must be created through an
explicit call.

## Languages for model-driven programs

Three 2026 papers sit close to what Skep's later milestones attempt.

Nightjar lets a prompt embedded in Python read and write the host program's
variables, mutate its objects by reference and alter control flow. It
defines the boundary as effects the model emits and handlers the host
runs. Programs were 39.6% shorter than hand-written equivalents, with
average pass rates 4 to 19% higher, at 0.4 to 4.3 times the run time, and
passing
references instead of copies let a graph task scale past the context
window. The authors name safety as open, since the model manipulates the
heap directly
([Cheng 2026](https://doi.org/10.48550/arXiv.2512.14805)).

On replay, a small tool paper records every model and tool exchange at the
transport layer and serves the recording back with the network closed. All
250 replays of five workloads reproduced their recordings
([Mudasiru 2026](https://doi.org/10.48550/arXiv.2607.16200)). It records
network traffic only, not file or database effects, and matches requests by
exact hash.

Nexa is the nearest neighbour by description: a language and VM for agent
workflows with prompts and tool calls as primitives, actors for
concurrency, and copy-on-write state that snapshots in constant time
([Ouyang 2026](https://doi.org/10.5281/zenodo.19994262) (not read in
full)). It is an unreviewed preprint.

## Consequences for Skep

| Question | What the evidence says | Action |
|---|---|---|
| What to build first | Caching and specialisation dominate | Inline caches and quickening in M0.5 |
| How far to take caches | Patching cache code gains nothing measurable | Keep caches as data; go polymorphic before going native |
| Tail-call dispatch | About 5%, needs compiler extensions | Optional build flag, later |
| Tier 1 expectation | 1.3 to 2 times in Lua, Smalltalk and R VMs, far less in CPython | Measure the interpreter first; do not assume a JIT pays |
| Tier 1 design | Ahead-of-time specialisation fits a snapshotting environment | Evaluate specialising frozen methods at publish time before a run-time JIT |
| Journal cost | About 10% for ordering-based recording | Keep the design; record order and external input only |
| Cross-vat cycles | CRGC collects them and survives node loss, at 6 to 18% | The candidate for open decision 6; cross-vat sends will pass through export tables anyway |
| Caches and frozen code | Shared code cannot be rewritten in place | Move caches out of the method into a per-vat table before M2 |
| A JIT on edge boards | Copy-and-patch ports per architecture by hand | Another reason to try ahead-of-time specialisation first |
| Synthesised methods | Effects and handlers describe the model boundary; safety is open | Model requests go through capability objects, as planned |
| Journal contents | Recording model and tool responses is sufficient for replay | Journal at the port, including the model's replies |

Coverage: Poirier 2025, Bhattacharya 2026 and Mudasiru 2026 I read as
extracted full text; Cheng 2026, Plyukhin 2025 and Kocourek 2025 came to me
as an automatic summary of their full text, as did parts of the six papers
of the first pass, so check an exact number against the paper before
reusing it. The second pass walked citations forward in OpenAlex from
copy-and-patch, weval, Deegen, Orca and the two actor papers, and swept
SciSpace and OpenAlex by keyword; OpenAlex's semantic search was
unavailable, and five papers found this way could not be opened (two Zenodo
files hit the fetch service's limit, HAL and ACM refused the fetch).
