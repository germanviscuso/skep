# Skep

A programming language and virtual machine for agents: a live, persistent
world of objects, in the tradition of Smalltalk and Self, where each agent
runs in an isolated heap of its own, can do only what it was handed, and can
ask a model for a method it is missing.

A program in Skep is not a script that calls models. It is an environment:
objects that are there while you look at them, change them and repair them,
that are saved as they stand and go on tomorrow, and whose runs can be played
again exactly. The compiler, the debugger, the prompt and the editor are
objects in it, written in Skep.

A skep is a woven straw beehive: one container, holding a colony.

- [Where it comes from](#where-it-comes-from)
- [What works, and what does not yet](#what-works-and-what-does-not-yet)
- [Build](#build)
- [A tour](#a-tour)
- [How it is made](#how-it-is-made)
- [Documents](#documents)
- [Licence](#licence)

## Where it comes from

Little in Skep is new. What is, is having these in one small system.

| From | What was taken | What is different here |
|---|---|---|
| **Smalltalk** | Everything is an object and everything is done by messages, control flow included. The image, which is the program and is saved whole. A debugger that keeps the failed computation, so that it is mended and goes on. The workspace (do it, print it, inspect it), filing in and out. Most of the syntax | There are no classes. A method that does not say what it answers answers `nil`, not `self`. No globals |
| **Self** | Objects without classes: slots, cloning, and parents that messages are passed on to. Reading a slot is a message. Mirrors: looking into an object is a right of its own. The outliner, which the editor is. In the VM, maps and inline caches | One assignable slot has one setter message and there is no `super` or resend yet |
| **E** | Vats: a heap, a queue and one turn at a time. The eventual send `<-`, which answers a promise at once, so a remote call never looks like a local one. Messages to promises, and promises that break. Object capabilities: a reference is the right to use it, and nothing is reachable by name alone. References across machines that cannot be guessed | Every agent has a vat. Mostly references cross and not copies; what may be copied cannot be declared yet |
| **Erlang** | Supervisors, which hear of errors that nobody took. Heaps that share nothing and are collected each by itself. Turns set down after an amount of work and not of time | A vat holds many objects, not one process's loop, and is asked by sending to any it has given out |

From newer languages for agents, which were read at the end of 2026:

| From | What was taken |
|---|---|
| [tacit](https://github.com/lampepfl/tacit) (EPFL, Scala 3) | A model writes a piece of code over the objects it was handed instead of making one tool call at a time; and a tool's answer can stay where it is, with the model given only a name for it |
| [Quasar](https://agentlanguages.dev/languages/quasar/) (Penn) | Code as the model's action, too; and a person is asked once about all that waits for a yes |
| [Jac](https://jaclang.org/) | A question to a model answers a value of the kind that was asked for, checked, and not a text to be parsed |
| [Zero](https://agentlanguages.dev/languages/zero/) (Vercel Labs) | Errors have a stable kind beside their text, for programs and models to go by |
| [Goose](https://github.com/aardappel/goose) | Bytes from elsewhere are checked in full before they become objects |
| [Unison](https://www.unison-lang.org/), [Jacquard](https://agentlanguages.dev/languages/jacquard/) | Code known by a hash of what it is. So far only a package's fingerprint; methods are planned |

Some libraries are written after others' ideas, and say so: tests after
SUnit, parsers after PetitParser, encrypted links after the Noise protocol
(with [Monocypher](https://monocypher.org/)'s functions beneath), and tools
for models are spoken of in MCP. [`SPEC.md`](SPEC.md) has the reasons, and
what was looked at and left.

## What works, and what does not yet

This is an experiment, built since December 2026 and changing. It is tested
(some 1,100 runs: plainly, with a collector that runs at every allocation, in
slices, and on several threads), and it is not used in production by
anyone.

Works today:

- the language, its debugger, and a compiler that compiles itself
- vats, promises and supervisors, on one thread or several
- saving and loading the whole running environment; a journal that makes a run
  repeatable and lets it survive a crash
- methods a model writes, checks by example, and agents with tools, memory,
  budgets and crews; MCP as a server and as a client
- environments that talk to each other, encrypted
- an editor in the browser, and packages
- libraries for collections, dates, JSON, HTTP (both sides), sockets, files,
  processes, parsing, searching and testing

Not yet, and worth knowing before you start:

- **The syntax may change.** So may names. There is no promise of
  compatibility.
- **A saved image belongs to the build that saved it.** Another build
  refuses it. Source, in files or packages, is what lasts.
- It is an interpreter. On small benchmarks it takes from as long as Python to
  two and a half times as long, and a seventh of it in the two that are about
  messages and promises between actors (`ring` and `asks`; `make bench`).
- No `super`, no types, no breakpoints, no timers, no time zones by name.
- A package is trusted: it runs in the vat that loads it.
- It runs on 64-bit Linux and macOS.

[`ROADMAP.md`](ROADMAP.md) has what is next.

## Build

A C99 compiler and `make` are all it needs.

```
make
make test
build/skep
```

`build/skep file.skep` runs a file and `build/skep -e '3 + 4'` a piece of
code. `curl` is used for https and for asking models.

## A tour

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

An object is written out between `(|` and `|)`. `left := 7` is a slot that can
be set, `price = 3` one that cannot, and `parent* = other` one where messages
go that the object does not understand. Another is made with `clone`.

### Errors that wait for you

A statement that fails is kept as it stood. Put right what was wrong, and it
goes on from there:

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

`editor open.` opens a page in your browser: outlines of the objects in every
vat, methods changed where they stand, a workspace with Smalltalk's commands
and keys, a debugger that marks the message it is at, who sends and who has a
message, and the changes you made, each of which can be put back. Objects,
methods and changes are filed out and in. It is a Skep program in the
environment it shows, and needs no prompt:

```
build/skep --load work.image -e 'editor open'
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

`spawn:` puts a copy of an object into a vat of its own. Vats share nothing
they can change, so `--threads 4` runs them at the same moment with no change
to the program; without it they take turns in the same order every time.

### Saving, and playing a run again

```
skep> environment save: 'work.image'
false
$ build/skep --load work.image
skep> counter <- add: 1
a promise for 8
```

Everything is in it: objects, vats, messages on their way, halted turns. With
`--journal FILE` what comes in from outside is written down as well, so a
program that was killed goes on, and `--rerun FILE` does the same run again,
to the byte, with no model and no clock.

### Methods a model writes

A method can say what it is for and leave out how. The first call has a model
write it; it is tried against its examples, installed, and is then a method
like any other, to be read and changed:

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

`model` is a port to a driver, a program that asks an endpoint with an
OpenAI-compatible chat route. One is included:

```
SKEP_MODEL_URL=https://host/v1 SKEP_MODEL_NAME=a-model SKEP_MODEL_KEY=... \
    build/skep --driver "build/skep tools/driver.skep" --record run.replies hello.skep
build/skep --replay run.replies hello.skep
```

The second line runs it again from what was recorded, with no model there.

### Agents

What an object says it is for is what a model is told it can do with it:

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

`ask:as:` answers a value (`as: #integer`). Any object can be handed over as a
tool, in this vat or another or behind a link, and so can another agent or a
program that speaks MCP. Agents have conversations and memories, which are
objects and are saved with the environment, and crews of them run side by side
with limits on what each may use.

### Environments that talk to each other

```
skep> (links listenOn: 7001) publish: shop
'skep://UJ6zOH1RqDoKFYSZcKZ4cofj9dywzT84tMts6sEvPG8@127.0.0.1:7001/UcYziAqOae40GjutKQVMzA'
                                        and in another environment:
skep> shop := links open: 'skep://UJ6zOH1R...'
skep> shop <- sell: 3
a promise for 7
```

The address is the right to use the object, and has the key the link is
encrypted with.

### An environment that stays up

`build/skep --serve /tmp/hive` keeps an environment running, and
`build/skep --ask /tmp/hive` is a prompt for it. A coding agent can be let in
as well, by MCP:

```
claude mcp add --transport stdio skep -- $PWD/build/skep $PWD/tools/mcp.skep /tmp/hive
```

It can then look at, change and debug what is running. (That is everything the
environment can do: commands and files of the machine, too.)

### Packages

A package is a folder of source that says what it needs and what it asks to be
handed. An environment loads it, and what is changed in it while it runs is
saved back where the text has it, comments and layout kept:

```
skep> stock := packages load: 'stock' granting: #(clock)
(| shelf. till |)
skep> (packages at: 'stock') save
```

Two are in `examples/`.

## How it is made

The VM is some 16,000 lines of C99 with no dependencies: memory, the
interpreter, lookup, turns, snapshots, and primitives that show its state.
Everything else, some 17,000 lines, is Skep in the environment: numbers and
strings, the compiler, the debugger, the web server the editor runs on. The
trend is for more to leave C.

A build begins with a kernel compiled before (`boot/seed.kernel`, a text), and
the tests check that what comes of it, given its own source, makes itself again
byte for byte. The repository's own tools are Skep programs too, the test
runner among them.

## Documents

- [`docs/LANGUAGE.md`](docs/LANGUAGE.md): the tutorial. Every example in it was
  run. Section 16 is for who knows Smalltalk
- [`SPEC.md`](SPEC.md): the design, each decision with its reason, and what was
  measured
- [`ROADMAP.md`](ROADMAP.md): what is done, what is next, what is known to be
  missing
- [`RESEARCH.md`](RESEARCH.md): the reading on virtual machines behind it
- [`CLAUDE.md`](CLAUDE.md): a map of the source, its commands, and the rules
  that keep it right, for people and for coding agents
- [`editors/vscode`](editors/vscode): colours for `.skep` files

## Licence

MIT (`LICENSE`), with parts from elsewhere under their own: today that is
Monocypher, under BSD-2-Clause or CC0. What may come in, and how it is marked,
is in [`THIRD-PARTY.md`](THIRD-PARTY.md): as in Pharo, that includes parts
under the Apache License 2.0.
