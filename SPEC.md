# Skep specification, version 0

Skep is a programming language and virtual machine for agents. It is not a
scripting language that calls models. It is a live environment, in the
tradition of Smalltalk and Self, in which each agent is a running object that
can be inspected, changed and kept alive across restarts.

A skep is a woven straw beehive: one container holding a colony.

This document records what has been decided, what M0 implements, and what is
still open. `ROADMAP.md` tracks progress.

## 1. Decisions

| Area | Decision | Reason |
|---|---|---|
| Object model | Prototypes with slots and parent delegation, as in Self. No classes. | One agent can be specialised without touching behaviour shared by others. |
| Isolation | One vat per agent. A vat is a heap, a mailbox and one thread of control. | No data races, per-agent memory and CPU accounting, and an agent that can be saved or moved on its own. |
| Sends | Synchronous inside a vat. Between vats, only eventual sends that return a promise. | A network call can never look like a local one. |
| Shared behaviour | Frozen (deeply immutable) objects in a space all vats can read, organised into versioned lineages. A vat adopts a new version in a turn of its own. | Shared mutable parents would break isolation; copies would never update. |
| Authority | Object capabilities. No ambient authority: code can reach only what it holds a reference to. Reflection goes through mirrors. | It is the sandbox for code written by a model. |
| Persistence | A snapshot of each vat plus a journal of the messages it received. | Crash recovery, durable execution and replay, provided every outside influence arrives as a message. |
| Typing | Dynamic and strong. Optional, pluggable type checking later. Shapes checked at vat boundaries. | Shapes double as tool descriptions for a model. |
| Synthesis | A message that is not understood can be answered by having a model write the method. Supported from M1. | See section 7. |
| VM language | C99, no dependency beyond the C library and a small host interface. | Builds everywhere. |
| First targets | 64-bit little-endian Linux-class machines, including edge boards with an NPU. | One image format for arm64 and x86-64. |
| Syntax | Close to Smalltalk and Self for now. Not final. | Decided to defer. |

## 2. Values and objects (implemented)

A value is one 64-bit word: a 63-bit small integer, a pointer to a heap
object, or one of `nil`, `true` and `false`.

Heap objects are slot objects, arrays, strings, symbols, floats, methods,
blocks and contexts. A slot object has named slots. Each slot is one of:

- a **constant** slot: `name = value`
- an **assignable** slot: `name := value`, which also answers `name: newValue`
- a **parent** slot: either of the above with `*` after the name

A slot whose value is a method runs the method when the slot is read.

Objects cloned from the same literal share a **map** that records their slot
names and kinds. Slot values live in the object.

### Lookup

Sending `foo` to an object looks for a slot named `foo`:

1. in the object itself,
2. then in its parents, depth-first in slot order,
3. then in `traits object`, which every lookup falls back to.

Integers, floats, strings, symbols, arrays, blocks, `nil`, `true` and `false`
start the search at the matching object in `traits`. Parent slots may form
cycles; a search that visits more than 512 objects gives up.

An assignment `x := v` inside a method stores into the method's own variable
`x` if there is one. Otherwise it stores into the slot `x` found by lookup
from `self`, which may be in a parent. At the top level it creates the slot
in the lobby if it does not exist.

### No ambient names

A method sees its arguments, its temporaries, `self`, and whatever lookup
from `self` finds. It does not see the lobby. A name typed at the prompt is
visible inside a method only if the method's receiver inherits it or receives
it as an argument. This is deliberate: it is the capability rule applied to
names.

## 3. Syntax (placeholder)

```
"a comment"
3 + 4                          binary message
'hello' size                   unary message
items at: 1 put: 'x'           keyword message
x := 10.                       assignment; statements end with a period
(| x := 0. y := 0 |)           object with two assignable slots
[ :a :b | a + b ]              block with two parameters
{ 1. 2. 3 }                    array
#name   'text'   42   3.14     symbol, string, integer, float
^ value                        return
```

An object literal with methods:

```
point := (|
    x := 0.
    y := 0.
    + other = ( | p | p := self clone. p x: x + other x. p y: y + other y. p ).
    printString = ( 'point(' , x printString , ', ' , y printString , ')' ).
|).
```

Rules worth knowing:

- Precedence is unary, then binary, then keyword. Binary messages run left
  to right with no arithmetic precedence: `2 + 3 * 4` is 20.
- A method returns the value of its last statement. An empty method returns
  `self`. `^` returns early; inside a block it returns from the method the
  block was written in.
- After `=`, a parenthesis that holds code is a method: `x = ( 3 + 4 )`
  defines a method. Write `x = 7` or `x := 3 + 4` for a value.
- `(| ... |)` with nothing after the closing bar is an object.
  `( | a b | ... )` with code after it is a method with temporaries.
- Slot values are computed where the literal is written, each time it runs.
- Write a space before the parent marker's `=`: `parent* = traits object`.
- Names starting with `_` are primitives and are for the prelude.
- Strings accept `''` for a quote and the escapes `\n`, `\t`, `\r`, `\\`.
- Indexing is 1-based.

The grammar is at the top of `src/compile.c`.

## 4. Execution (implemented)

Each activation is a **context**: a heap object holding the receiver,
arguments, temporaries, evaluation stack, program counter and a link to its
sender. The interpreter's entire state is the current context.

Consequences:

- A send never recurses in C. Call depth is limited by a counter (100,000),
  not by the C stack.
- `skep_run(vat, fuel)` executes at most `fuel` bytecodes and returns
  `SKEP_YIELD`. Calling it again continues exactly where it stopped. The
  same program executes the same number of bytecodes however it is sliced.
- A vat can be stopped at any instruction boundary with all of its state in
  its heap. Snapshots, suspension during synthesis and migration rely on this.
- Primitives never call back into the interpreter. A primitive that needs
  code to run (a block's `value`) installs a context and returns.

Loops do not recurse. `whileTrue:` and the others are written in the prelude
with `_Restart`, which runs the current method again from its first
instruction.

A runtime error aborts the current top-level statement and reports the chain
of methods that were running. There is no way yet to catch an error in Skep.

The bytecode set is listed in `src/vm.h`.

## 5. Memory (implemented)

Each vat has its own heap and its own collector. Allocation bumps a pointer.
A collection copies everything reachable from the vat's roots into a new
space (Cheney's algorithm) and frees the old one. The heap doubles when live
data passes half of it.

Objects move. C code that holds a value across an allocation must keep it on
the vat's root stack. The test suite runs every test with a collection on
every allocation to catch violations.

An object that gains more slots than it has room for is replaced by a larger
one, and every reference is redirected in one collection.

## 6. The host interface (implemented)

`src/skep.h` is the whole embedding API. The VM asks the host for nothing but
a text output function. `src/main.c` is one host: a REPL and a file runner.

## 7. Planned, not built

**Vats (M2).** Many vats in one image. Far references, eventual sends,
promises with pipelining, a scheduler that runs each vat on at most one
thread at a time. `freeze` and the shared space for frozen objects.

**Synthesised methods (M1).** Two modes:

- *Declared intent*, the default: a method written as a selector and a
  description with no body is written by a model on first call.
- *Open world*, opt-in per agent: any message that is not understood is
  synthesised, after first checking for near-miss selectors.

Synthesis happens only if the vat holds a synthesiser capability. The vat's
turn is suspended while the model works and resumes at the same send. The
model is shown shapes, slot names and source through mirrors, not argument
contents. The result is installed as a slot on that one agent with its
provenance, in `probation` status, and never changes shared behaviour until
it is published into a lineage. The returned source is journaled, so replay
does not call the model again. The model is reached through a host port to
an external driver process; the VM contains no network code.

**Persistence (M3).** Snapshot and journal per vat, deterministic replay.

**Lineages and remote vats (M4).** Versioned frozen traits with upgrade
turns. A transport that carries the same eventual sends between machines,
content-addressed frozen objects, references that break visibly on partition.

**Environment.** A headless image with a wire protocol for inspect, evaluate
and send, exposed over MCP as well, with a web or terminal front end.

## 8. Open decisions

1. The final syntax and message names.
2. Whether indexing stays 1-based.
3. Integer overflow: an error today. Big integers or promotion to float are
   the alternatives.
4. How errors are handled inside the language: exceptions, or failure as a
   broken promise only.
5. How much authority synthesised code gets. Today's plan gives it the full
   authority of the object it is installed on.
6. Garbage cycles that span vats. Current plan: vats have explicit lifetimes
   under supervisors, as in Erlang.
7. The name. No programming language is called Skep, but a small tool for
   sandboxing coding agents was published on PyPI as `skep` in November 2026
   and installs a `skep` command.

## 9. Known simplifications in M0

- No inline caches. Every send does a full lookup.
- Contexts are always heap-allocated.
- At most 255 literals per method and 64 arguments plus temporaries.
- Symbols are never collected.
- Strings are bytes; there is no Unicode awareness.
- No cascades (`;`), no radix literals, no character literals.
- Constant slot values live in each object rather than in the shared map.
