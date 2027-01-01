# Skep

**The programming environment for the agentic AI era**: a prototype-based,
message-passing language, a small virtual machine in C99, and a persistent live
environment, designed together for programs in which part of the code is written by
a model while they run.

An agent is usually a loop around an API, in a language that has no notion of it.
Its state, its authority, its isolation from other agents, and whether a run can be
suspended, inspected or repeated are then conventions of a library. In Skep they are
properties of the runtime:

| Pillar | What it is |
|---|---|
| **Language** | Dynamically typed, purely object-oriented: every operation is a message send, control flow included. Prototypes with slots and parent delegation in place of classes. Smalltalk's message syntax, Self's object syntax, E's eventual send |
| **Agents as actors** | Each agent lives in a *vat*: a private heap with its own garbage collector, a mailbox, and an event loop that runs one turn at a time. Vats communicate only by asynchronous sends that answer promises, and run on one thread or several |
| **Authority** | Object capabilities, enforced by the VM between vats. There are no globals and no ambient I/O: clock, files, network and models are *ports*, unforgeable references that have to be handed over |
| **Environment** | The running system is the program. Objects, vats, messages in flight and suspended computations are saved as one image and resumed in another process. A journal of external input makes a run durable, and replayable to the byte |
| **Models in the loop** | A model is a port. It can write a missing method, repair one that failed, act by writing code over its tools, call tools, or answer a typed value. What it writes is compiled to bytecode, verified, tried against executable examples, metered, and kept with its provenance |
| **Reflection** | Compiler, debugger, prompt and editor are written in Skep and live in the environment they operate on. Mirrors give access to objects, methods, bytecode, contexts and vats, to code and to agents alike |
| **Virtual machine** | C99, no dependencies. A stackless bytecode interpreter with maps and inline caches, a copying collector for each vat, a bytecode verifier, preemption by fuel and not by time, deterministic scheduling |

It is a programming environment, made public Jan 1 2027: complete enough to write programs
in, and in alpha status right now ([Status and limitations](#status-and-limitations)).

"A skep is a woven straw beehive: one container, holding a colony."

- [What a model can do](#what-a-model-can-do)
- [Language and lineage](#language-and-lineage)
- [Download](#download)
- [Build](#build)
- [Demo: an LLM benchmark run by agents](#demo-an-llm-benchmark-run-by-agents)
- [A tour](#a-tour)
- [Security model](#security-model)
- [Implementation](#implementation)
- [Status and limitations](#status-and-limitations)
- [Documents](#documents)
- [Licence](#licence)

## What a model can do

The VM knows nothing of models. Everything here is library code over one port that
takes a text and answers one, so every exchange can be recorded, replayed and
tested without a model.

- **Synthesise a method.** A slot may be declared with a description and no body.
  The first send suspends the turn and asks the model. The request holds the
  receiver's structure and the kinds of the arguments, never the contents of a slot.
  The reply is compiled by rules that admit method definitions only and no
  primitives, run against the declaration's examples on a copy of the object, and
  then against the waiting call. What fails is sent back with the reason, three
  times at most.
- **Repair one.** A method with no examples is installed as *provisional*. If it
  later raises an error, the send is intercepted before its caller sees it, the
  method is rewritten inside a transactional attempt, and the call is retried.
- **Act by writing code.** In place of one tool call at a time, a model can write a
  Skep program over its tools. It runs in a fresh vat that holds the tools and
  nothing else, with limits on fuel, memory and calls.
- **Call tools.** A method with a description is a tool, and its schema is derived
  from its signature. So is any object, in this vat, in another, or behind a
  network link, and any MCP server.
- **Answer a value.** `ask:as:` takes a type and answers a checked value of it and
  not a text. Large or private results stay in the environment, and the model is
  given a handle.

Every method a model wrote records its origin, the kind of request, the number of
attempts, and what it passed. It can be read, edited, approved or removed like any
other. Agents have conversations and searchable memories, which are objects, and run
in supervised crews under token and call budgets.

## Language and lineage

**The syntax is Smalltalk's and Self's**, and can be read at once by who knows them:

- From **Smalltalk**: unary, binary and keyword messages and their precedence
  (`list size`, `3 + 4`, `list at: 1 put: 2`); block closures with non-local return,
  `[ :x | x + 1 ]`; `:=`, `^`, the full stop as separator and the cascade `;`;
  `'string'`, `#symbol`, `#(1 2 3)`, `{ 1. 2 }` and `"comments"`.
- From **Self**: object literals as slot lists, `(| x = 3. y := 4 |)`; methods as
  slots that hold code, `double: n = ( n * 2 )`; and parent slots marked with a
  star, `parent* = shop`.
- From **E**: `<-`, the eventual send.

Skep adds descriptions and examples to slot declarations, which are what a model is
given and what it is held to, and names with a leading `_`, which are private to a vat:

```
account := (|
    parent* = traits object.
    _balance := 0.
    balance = ( ^ _balance ).
    deposit: n = ? 'Add n to the balance, and answer the new balance'
        example: (self deposit: 5) = self balance
        ( _balance := _balance + n. ^ _balance ).
|).
account deposit: 10.
```

Most of the ideas are old, and the contribution is their combination in one small
system:

| From | Adopted | Different in Skep |
|---|---|---|
| **Smalltalk** | Uniform message passing; the image as the program; a resumable debugger over reified contexts; the workspace; filing in and out | No classes, no metaclasses, no globals. A method with no explicit answer answers `nil` and not `self`, since between vats an answer is a grant of authority |
| **Self** | Prototypes, slots, delegation through parents, uniform access to state and behaviour; mirrors, which make reflection a separate capability; the outliner; in the VM, maps and inline caches | Each assignable slot has one setter. No resend yet. Interpreted: none of Self's compilers |
| **E** | Vats, turns, eventual sends, promises that accept messages and propagate errors; object capabilities; unguessable references across machines | One vat for each agent. Objects cross as references; pass-by-copy and guards cannot be declared yet |
| **Erlang** | Supervision; heaps that share nothing and are collected independently; preemption by reductions | A vat holds a graph of objects with many entry points and not one receive loop |
| **Newspeak** | No static state; reflection only through mirrors that were handed over | Enforced between vats and not between modules |

From languages for agents, surveyed in December 2026:

| From | Adopted |
|---|---|
| [tacit](https://github.com/lampepfl/tacit) (EPFL, Scala 3) | Code as the model's action, over capabilities it was given; results that stay in the runtime, with a handle for the model |
| [Quasar](https://agentlanguages.dev/languages/quasar/) (Penn) | Batched approval: a person is asked once about all pending effects |
| [Jac](https://jaclang.org/) | Typed results of model calls, checked at the boundary |
| [Zero](https://agentlanguages.dev/languages/zero/) (Vercel Labs) | Stable, machine-readable kinds of errors |
| [Goose](https://github.com/aardappel/goose) | Full validation of untrusted bytes before objects are made of them |
| [Unison](https://www.unison-lang.org/), [Jacquard](https://agentlanguages.dev/languages/jacquard/) | Content-addressed code. So far fingerprints of packages; methods are planned |

Libraries follow named designs too: SUnit for tests, PetitParser for parser
combinators, BM25 for search, the Noise protocol for links (over
[Monocypher](https://monocypher.org/)), and MCP for tools. [`SPEC.md`](SPEC.md)
records each decision with its reason, and what was considered and rejected.

## Download

[Releases](https://github.com/germanviscuso/skep/releases) have a `.tgz` for each system:
`macos-arm64`, `macos-x86_64`, `linux-x86_64` and `linux-arm64`. It holds the program, the
documents, the demo and the examples, and needs no installation:

```
curl -L https://github.com/germanviscuso/skep/releases/download/v1.0.0-alpha.1/skep-1.0.0-alpha.1-macos-arm64.tgz | tar xz
cd skep-1.0.0-alpha.1-macos-arm64
bin/skep
```

Where the documents say `build/skep`, it is `bin/skep` here. Each archive has its SHA-256
beside it. macOS 13 or later; on Linux, glibc 2.35 or later. A Mac refuses to open a
program that a *browser* downloaded and that Apple has not been sent:
`xattr -dr com.apple.quarantine skep-*` allows it.

## Build

From source, with a C99 compiler and `make`:

```
make
make test
build/skep
```

`build/skep file.skep` runs a file, `build/skep -e '3 + 4'` an expression, and
`build/skep` alone is an interactive prompt. `curl` is needed for https, and so for
most model endpoints.

## Demo: an LLM benchmark run by agents

Agents put ten questions of MMLU to a model of your choice, concurrently, each in a
vat of its own, while the editor shows the run: connect to an endpoint, choose a
model, see the estimated cost, start, watch, stop. It needs a key for
[OpenRouter](https://openrouter.ai). A run is some 1,300 tokens, a small part of a
cent with most small models.

```
OPENROUTER_API_KEY=sk-or-... build/skep demos/benchmark/start.skep
```

The key is read by the shell and never enters the environment. The demo is some 500
lines of Skep and no HTML. [`demos/`](demos/README.md) has other endpoints, a run
without a browser, and how it is made.

## A tour

One example of each mechanism. [`docs/TOUR.md`](docs/TOUR.md) has sessions to paste
at the prompt, with the output of each.

### Objects and messages

```
skep> shop := (|
  ...     left := 7.
  ...     sell: n = (
  ...         n > left ifTrue: [ ^ self error: 'not enough' ].
  ...         left := left - n.
  ...         ^ left ).
  ... |).
(| left. sell: |)
skep> shop sell: 2
5
skep> { 1. 2. 3. 4 } collect: [ :n | n * n ]
{1. 4. 9. 16}
```

`left := 7` declares an assignable slot, `price = 3` a constant one, and
`parent* = other` a parent, to which lookup is delegated. `clone` makes a new object
of the same shape that shares the methods.

### Resumable errors

An error at the prompt suspends the turn with all its contexts. Repair the cause
and resume:

```
skep> shop addSlots: (| sellAll = ( ^ self sell: self rest ) |).
(| left. sell:. sellAll |)
skep> shop sellAll
error: 'rest' is not understood by an object
  in sellAll
  in <top>
halted: `debug` is this turn. Look with `debug stack`; step with `debug step`; go on with `debug retry` or drop it with `debug terminate`.
skep[1]> shop addSlots: (| rest = ( ^ left ) |).
(| left. sell:. sellAll. rest |)
skep[1]> debug retry
0
```

### The editor

`editor open.` serves an outliner of the live system to your browser: the objects of
every vat, methods edited in place, a workspace with Smalltalk's commands, a debugger
that marks the pending send in the source, senders and implementors, and a change log
in which each change can be reverted. It is a Skep program in the environment it
shows, and needs no prompt:

```
build/skep --load work.image -e 'editor open'
```

Programs extend it. An object describes its view as data (fields, buttons, tables,
progress), and the editor renders it and routes its events:

```
editor show: shop as: 'The shop'.
```

### Vats

```
skep> counter := traits vat spawn: (| n := 0. add: k = ( n := n + k. ^ n ) |).
a far reference
skep> counter <- add: 3
a promise for 3
skep> (counter <- add: 4) whenResolved: [ :n | n printLine ].
7
a promise for 7
skep> counter add: 1
error: 'add:' is not understood by a far reference; send to it with <-
```

`spawn:` copies an object graph into a new vat and answers a far reference. Vats share
no mutable state, so `--threads 4` runs them in parallel with no change to the
program. On one thread the schedule is deterministic.

### Persistence and replay

```
skep> environment save: 'work.image'
false
$ build/skep --load work.image
skep> counter <- add: 1
a promise for 8
```

The image holds every vat, its queue, its promises and its halted turns. With
`--journal FILE` all external input is logged as well: a killed process recovers from
the log, and `--rerun FILE` repeats the run to the byte, with no model and no clock,
runs on several threads included.

### Synthesised methods

A declaration gives intent and examples. The body is written at the first call,
checked, and installed as an ordinary method:

```
synth := traits synthesiser on: model.
bot := (|
    parent* = traits agent.
    synthesiser = synth.
    greeting := 'Hello'.
    greet: name = ? 'Greet the person by name, using greeting'
        example: (greet: 'Ada') = 'Hello, Ada'.
|).
(bot greet: 'Grace') printLine.
```

`model` is a port to a driver process for any endpoint with an OpenAI-compatible chat
route. One is included:

```
SKEP_MODEL_URL=https://host/v1 SKEP_MODEL_NAME=a-model SKEP_MODEL_KEY=... \
    build/skep --driver "build/skep tools/driver.skep" --record run.replies hello.skep
build/skep --replay run.replies hello.skep
```

The second line replays the recorded exchange without a model. A program that was
given the network needs no driver:

```
place := (http at: 'https://openrouter.ai/api/v1') withKey: 'OPENROUTER_API_KEY'.
model := traits model on: (traits chat over: place) named: 'openai/gpt-5-mini'.
```

### Agents

Descriptions are the tool interface. The model is told what the object says it
offers, and the loop between them is a library:

```
keeper := (|
    parent* = traits agent.
    model = model.
    stock := 5.
    sell: anInteger = ? 'Take so many from stock, and answer how many are left'
        (
            stock := stock - anInteger.
            ^ stock ).
|).
keeper ask: 'Sell two, and say what is left.'
```

`ask:as:` answers a typed value (`as: #integer`). Tools may be objects of this vat, of
another or of another machine, other agents, or MCP servers. Conversations and
memories are objects, saved with the environment.

### Distributed objects

```
skep> (links listenOn: 7001) publish: shop
'skep://UJ6zOH1RqDoKFYSZcKZ4cofj9dywzT84tMts6sEvPG8@127.0.0.1:7001/UcYziAqOae40GjutKQVMzA'
                                        and in another environment:
skep> shop := links open: 'skep://UJ6zOH1R...'
skep> shop <- sell: 3
a promise for 7
```

A published address is a capability: it contains the public key of the door and a
128-bit secret, and holding it is the right to send to that object. References passed
over a link, in either direction, work like any far reference.

### A served environment

`build/skep --serve /tmp/hive` keeps an environment running behind a local socket, and
`build/skep --ask /tmp/hive` is a prompt into it. A coding agent can attach through
MCP:

```
claude mcp add --transport stdio skep -- $PWD/build/skep $PWD/tools/mcp.skep /tmp/hive
```

It can then inspect, change and debug the running system. (That is the owner's
access, files and commands of the machine included.)

### Packages

A package is a folder of source with a manifest of dependencies and requested
authority. It is loaded into the environment, where live changes can be written back
into its files with comments and layout kept, or started in a vat of its own:

```
skep> stock := packages load: 'stock' granting: #(clock)
(| shelf. till |)
skep> (packages at: 'stock') save
```

```
skep> stock := packages start: 'stock' granting: #(clock)
(| shelf. till |)
skep> stock shelf <- sell: 3
a promise for 4
```

## Security model

The vat is the unit of trust. Code inside one vat is mutually trusting, as in
Smalltalk. Between vats, on one machine or over a link, the VM enforces:

- **Methods only.** A message from another vat can call a method. It can neither read
  nor write a slot, whatever the slot is called: state is where an object keeps its
  capabilities.
- **`_name` is private.** A method whose name begins with an underscore is callable
  only from its own vat.
- **Built-in behaviour is closed by default.** What an object inherits from the system
  (`addSlots:`, `clone`, `rewrite:because:`) cannot be called from outside unless the
  library opens it. An agent opens `ask:` and `ask:as:`.
- **No ambient authority.** No path of slots leads from a built-in object to a mirror, a
  vat, the compiler or the environment. Listing all vats takes the host's port.
  Code compiled at run time cannot name a primitive.
- **Confinement of foreign code.** `packages start:` runs a package in its own vat, with
  the authority it was granted and a reduced set of built-ins. Limits on fuel and memory
  that you set for it hold for every vat it starts. Code that a model writes as an
  action is confined in the same way.

```
skep> bank := traits vat spawn: (| _gold := 100. gold = ( ^ _gold ) |).
skep> bank <- gold
a promise for 100
skep> bank <- _gold
a broken promise: '_gold' is private: a name that begins with _ is for its own vat
skep> bank <- addSlots: (| gold = ( 0 ) |)
a broken promise: 'addSlots:' is built in, and not for another vat
```

Not covered: covert channels and timing; the number of vats a package starts; flaws in
the trusted base, which is the VM and the built-in libraries. A package that is
*loaded* and not started, and a method that a model writes *into* an agent, run
with the authority of that vat. Whoever reaches the editor, or a served
environment, has its owner's authority: keep both on your own machine. Neither
this model nor the encryption of links has been reviewed by a third party.
[`docs/SECURITY.md`](docs/SECURITY.md) has the model in full, with attacks to try.

## Implementation

The VM is some 17,800 lines of C99: memory, interpreter, lookup, scheduling, snapshots,
journal, and primitives that expose its state. Policy is not in it. Another 17,800
lines are Skep: numbers, strings and collections, the compiler, the debugger, agents,
HTTP, the editor.

- **Execution.** Activations are heap-allocated contexts, so the C stack is never part of
  the state of a program, and a vat can be suspended, copied, saved or moved at any
  send. Fuel is charged at sends and backward jumps. Given the same input, slicing and
  garbage collection do not affect what is executed.
- **Dispatch.** Objects made by one literal share a map. Each send site has a
  monomorphic inline cache.
- **Memory.** Each vat has its own heap with a copying collector, so there is no global
  pause. The built-in objects are one frozen copy that all vats share; a vat starts in
  about 10 microseconds.
- **Bootstrap.** The compiler is written in Skep. A build starts from a compiled seed
  (`boot/seed.kernel`, a text), and the tests check the fixed point: the compiler,
  compiled by itself, reproduces itself byte for byte.
- **Testing.** Some 1,200 runs: plainly, with a collection at every allocation, in slices
  of 7 units of fuel, on several threads, and again from the journal of each; and the
  same under address, undefined-behaviour and thread sanitizers. The test runner, like
  the repository's other tools, is a Skep program.

## Status and limitations

Skep is in **alpha**: the current version is **1.0.0-alpha.1**. Versions follow Semantic
Versioning, and lead through beta to 1.0.0. [`docs/RELEASES.md`](docs/RELEASES.md) says
what each stage promises and what has to be true to reach the next. In short:

| Stage | What it means |
|---|---|
| **Alpha** (now) | Everything below works and is tested. The language can still change, and the changelog says what to change with it |
| **Beta** | The language is settled, and an environment saved by one version opens in the next |
| **1.0** | Isolation and encryption independently reviewed, and compatibility kept throughout 1.x |

Implemented:

- The language, with a self-hosted compiler and a resumable debugger
- Vats, promises, supervisors, limits, forks and transactions, on one thread or several
- Images; journals, for crash recovery and for replay
- Synthesised and repaired methods; agents with tools, typed answers, code as action,
  memory, budgets and crews; MCP, server and client
- Isolation between vats; encrypted links between environments
- The editor, with front ends of programs in it; packages
- Libraries for collections, streams, dates, JSON, HTTP (both sides), sockets, files,
  processes, parsing, search and tests

Not there yet (those marked β are planned for beta):

**Compatibility**

- Syntax and names can change between alpha versions.
- An image is loaded by the build that saved it. Until environments can be upgraded (β),
  source, in files and packages, is the durable form.

**Language**

- `super` or resend (β); checks on what a method takes and answers (β); static or gradual
  types
- Radix literals, `16rFF` (β); identifiers beyond ASCII
- User-defined pass-by-copy between vats (β): numbers, strings, symbols and arrays are
  copied, all other objects are references

**Libraries**

- Timers, and with them a program's own timeouts (β); named time zones, regular
  expressions, database access, streaming of files
- TLS and compression in HTTP servers, which speak HTTP/1.1: put a proxy in front. HTTPS
  clients go through `curl`

**Tools**

- Breakpoints, evaluation in a debugger's context, completion, an editor for a remote
  environment

**Platform and performance**

- Runs on 64-bit Linux and macOS. Windows, 32-bit targets, and measurements on an edge board
  are to come
- A compiled tier. Skep is interpreted: on microbenchmarks it takes one to two and a half times as
  long as CPython, and a seventh as long in the two that exercise messages and promises
  between actors (`ring`, `asks`; `make bench`).

[`ROADMAP.md`](ROADMAP.md) has what is next.

## Documents

- [`docs/TOUR.md`](docs/TOUR.md): one short session for each mechanism, with its output
- [`docs/LANGUAGE.md`](docs/LANGUAGE.md): the language and the libraries. Every example
  was run. Section 16 maps Smalltalk onto Skep
- [`docs/SECURITY.md`](docs/SECURITY.md): the security model, its boundaries, and attacks
  to try against it
- [`SPEC.md`](SPEC.md): the design. Each decision with its rationale, and measurements
- [`RESEARCH.md`](RESEARCH.md): a survey of virtual machine techniques behind it
- [`docs/RELEASES.md`](docs/RELEASES.md): versions, and the path to beta and 1.0.
  [`CHANGELOG.md`](CHANGELOG.md) has what changed in each
- [`ROADMAP.md`](ROADMAP.md): what is done, what is planned, what is known to be missing
- [`demos/`](demos/README.md): complete programs
- [`CLAUDE.md`](CLAUDE.md): a map of the source, its commands and its invariants, for
  contributors and coding agents
- [`editors/vscode`](editors/vscode): syntax colours for `.skep` files

## Licence

MIT (`LICENSE`), with parts from elsewhere under their own: today that is
Monocypher, under BSD-2-Clause or CC0, and the questions of MMLU in the demo,
under MIT. What may come in, and how it is marked, is in
[`THIRD-PARTY.md`](THIRD-PARTY.md): as in Pharo, that includes parts under the
Apache License 2.0.
