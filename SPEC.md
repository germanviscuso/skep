# Skep specification, version 0

This document specifies Skep and records its design: what was decided and why, what
was tried and rejected, what was measured, what is implemented, and what is open.
`ROADMAP.md` has progress, `docs/LANGUAGE.md` the language for who writes programs in
it, and `docs/SECURITY.md` the security model.

Skep is a prototype-based, message-passing language, a virtual machine in C99, and a
persistent live environment, for programs made of agents, in which part of the code is
written by a model at run time. The requirements that shape the design:

- **Isolation and concurrency by actor.** An agent is an object in a vat: a heap, a
  mailbox, one turn at a time (section 8).
- **Explicit authority.** Object capabilities, no global names, every resource a port
  (sections 2, 6 and 8).
- **Execution state as data.** All of it is in the vat's heap, so that a computation can be
  suspended, inspected, copied, undone, saved and resumed at any send (sections 4 and 8).
- **Determinism.** The same external input gives the same run, which makes a journal enough
  to recover or repeat one (section 8).
- **Code from a model is data until it is checked**, and is metered and attributable after
  that (section 7).
- **A small VM.** It provides mechanism and exposes its state. Policy is Skep code, the
  compiler included (sections 6 and 8).

A running Skep is an *environment*: all its vats and what is in them. Written to a file it
is an *image*, from which another process resumes. The build makes one too, the boot
image, which every new environment begins as.

A skep is a woven straw beehive: one container holding a colony.

### Where it comes from

What was taken, and where in this document it is.

- **Smalltalk** (Kay, Ingalls, Goldberg and others, 1972 on). Objects and
  messages for everything, conditions and loops included; blocks that are
  closures and return from where they were written; the image as the program,
  and a system that is changed while it runs; contexts as objects, and with
  them a debugger that goes on from an error ("Halted turns"); methods kept
  with their source; the workspace's commands; filing out and in. Its syntax,
  but for objects. Not its classes, its globals, or `self` as the answer of a
  method that names none. Its names work where Skep has others
  (`lib/smalltalk.skep`).
- **Self** (Ungar, Smith, 1986 on). Prototypes: slots, parents, cloning, and
  no difference between reading a slot and sending a message (section 2).
  Mirrors, so that looking inside is a right apart. The outliner. In the VM,
  maps, and caches at each send. Not its copying down, nor its compilers.
- **E** (Miller, Barnes and others, 1997 on). The vat and its turns; `<-` and
  promises, which pass messages on and can break; object capabilities, and
  with them no global names and no powers that are not handed over (section
  8); what an object answers about itself to those who hold it (`offers`);
  addresses that are the right to an object ("Links between environments").
  Left for later: messages sent ahead to a promise's place, objects that travel
  as copies, guards, and facets made easy.
- **Erlang**. Supervisors and what they hear of; a heap for each, collected
  alone; messages that are copied; a turn set down after so much work. Not its
  processes, which are one loop each: a vat holds many objects, and a turn is
  atomic.
- **From languages for agents**, read on 30 December 2026: a value of the kind
  asked for, from Jac; answers that stay as objects under a name, and code as
  what a model does, from tacit; asking a person once, from Quasar; kinds of
  errors, from Zero; bytes checked before they are believed, from Goose. From
  Unison and Jacquard, a method known by its hash, which is planned. What each
  became and what was left is in `ROADMAP.md` ("Ideas from other languages").
- **Libraries** say in their own section whose ideas they are: SUnit (Beck),
  PetitParser (Renggli), BM25, Noise (Perrin), and Monocypher (Vaillant), whose
  code is in `src/monocypher.c` under its own licence.

## 1. Decisions

| Area | Decision | Reason |
|---|---|---|
| Object model | Prototypes with slots and parent delegation, as in Self. No classes. | One agent can be specialised without touching behaviour shared by others. |
| Isolation | One vat per agent. A vat is a heap, a mailbox and one thread of control. | No data races, per-agent memory and CPU accounting, and an agent that can be saved or moved on its own. |
| Sends | Synchronous inside a vat. Between vats, only eventual sends that return a promise. | A network call can never look like a local one. |
| Shared behaviour | Frozen (deeply immutable) objects in a space all vats can read, organised into versioned lineages. A vat adopts a new version in a turn of its own. | Shared mutable parents would break isolation; copies would never update. |
| Authority | Object capabilities. No ambient authority: code can reach only what it holds a reference to. Reflection goes through mirrors. | It is the sandbox for code written by a model (section 8, "The wall between vats"). |
| Answers | A method answers only what it says: its one expression, or `^`; otherwise `nil`. | What a method answers is handed to its caller, and between vats that is a grant. It should not happen by accident (section 3). |
| A small VM | The VM holds what cannot be written in Skep or must be trusted: memory, the interpreter, lookup, moving values between vats, switching turns, and primitives that show state. Everything else is Skep code in the environment, the compiler, the prompt and the editor included, and what is still in C is on its way out (`ROADMAP.md`). | A system that is defined in itself can be read and changed from inside, which is the point of a live one. A small VM is also the part that has to be right. The Skep code that defines the built-in objects is the kernel (the files of `kernel/`), in Smalltalk's sense of the word; making an environment from it is the bootstrap. |
| Time | What time it is comes through a port, as everything from outside does. A date or an instant is a value made of whole numbers, and the calendar is Skep code. No message answers the time from anywhere. | A clock read by a primitive would make a run impossible to repeat, and would be authority every method has without being given it. |
| Smalltalk's names | Where Skep does something under its own name, Smalltalk's name for it is provided as a wrapper that sends the Skep message (`lib/smalltalk.skep`). Nothing is replaced, no classes are added, and the kernel does not depend on that file. | A Smalltalk programmer should be able to guess. A wrapper costs one method and keeps one place where the behaviour is defined. |
| Reflection | The system can look at and change itself while it runs. Whatever the VM knows about a running environment (objects, methods and their source, errors, turns, promises, vats) should be reachable from Skep code as objects. A mirror is how, and holding one is the authority to. | A live environment is only live if it can be inspected and repaired from inside, by a person or by an agent. |
| Persistence | A saved image of every vat, plus a journal of what entered the environment from outside since: statements, answers of ports. What vats in the environment send each other is not written down; it follows. | Crash recovery, durable execution and replay, provided every outside influence comes in through the host. With one thread that is the whole of it. With several, the order in which vats touched what they share is an entry too (section 8, Threads); with vats on other machines the messages from outside the environment will be. |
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

### Integers of any size

There is one kind of integer to a program, and two to the VM: 63 bits in
the word itself, and beyond that an object (`T_LARGE`): a sign and parts of
30 bits. The VM keeps large ones, sends them between vats as it does
arrays, and knows that each is beyond every small one. It cannot add two.
When a primitive (`_NumAdd:` and the others) is asked something that comes
to a large integer or has one in it, it sends the same receiver and
argument another message, `largeAdd:`, whose answer is then its own
(`vat_instead`), and that is Skep (`kernel/large.skep`): schoolbook
multiplication, and division as in Knuth. So the interpreter's way for
small integers is as it was, and overflow, which was an error, is where
the other begins. (Changing over to floats was the other choice, and would
have made `n + 1 = n` true of some integers.)

Two primitives take an integer apart and put one together, `_IntLimbs` and
`_LimbsAsInteger:`. The second makes a small integer of what fits one, so a
number is never there in two ways, and `=` and `hash` need not know. `==`
of two large ones is about the object, as it is for floats. A mirror says
`integer` of both.

Two parts multiplied and two more added are still a small integer, which is
what 30 is for: with parts any larger Skep code could not multiply them.
Compared with an oracle (Python) on 240,000 random operations, with sizes
around where a part and a word end, there was no difference; `/` of two
small integers beyond 2^53 had been wrong in the last digit at times, since
both were rounded before they were divided, and goes the exact way now.

`bitAnd:` and the others are primitives for small integers and Skep for
large ones. A number below zero is what it is in two's complement with its
sign going on for ever.

### Texts and bytes

There are two kinds of string, and they are two kinds of object for the VM.
A *text* (`T_STRING`) is UTF-8 and never anything else: whoever makes one of
bytes that are not, whether that is the host with an answer or Skep code with
`asText`, gets U+FFFD in the place of what is no character, by the rule web
browsers have for how many bytes one stands for. *Bytes* (`T_BYTES`) are
whatever they are. `traits bytes` inherits from `traits string`, and what
differs is a dozen methods.

- *Places are characters.* `size`, `at:`, `codeAt:`, `copyFrom:to:` and
  `past:from:` count code points in a text and bytes in bytes, by the same
  primitives.
- *Finding one.* A text knows how many characters it has. If that is how many
  bytes it has it is ASCII, and a place is found by adding. Any other of more
  than 32 characters has a table behind its bytes, where every 32nd begins.
  Both are made with the text, in one pass over what was copied anyway.
  Nothing is remembered later (where the last one was found, say): vats on
  several threads share texts, and a run may not depend on it.
- *Why not wider characters in memory*, as Python has them and Smalltalk: a
  text would be written anew each time it goes in or out, and nearly all of
  them do; one emoji would make a text four times as large.
- *Equality and hash are of the bytes*, whichever kind the two are, so that
  what came from a socket can be compared with what a program has in quotes.
- *Ports.* The host is given bytes and gives them. Which kind an answer is to
  be is the asker's to say, `ask:` or `askBytes:`; a request that waits says
  so in its own frame, by what the answer will replace on the stack (nil or
  false), so there is nothing new in a vat's record or a journal.
- *Messages.* Both kinds cross to other vats as copies, and to other
  environments.
- *Sets of characters* are arrays (`traits string setOf:`), whose last place
  is for all characters beyond them.

Why not one kind that is both, as before: `at:` answered a third of a
character for whoever wrote in anything but English, a text cut to a length
could end in half of one, and that went into the JSON for a model.

The kernel and the libraries are written in ASCII (tools/kernel.skep sees to
it), since a method is told where its source is by the VM in bytes and by the
compiler in characters.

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
{ 1. 2. 3 }                    array of expressions
#(1 2 3)                       array of literals
#name   'text'   42   3.14     symbol, string, integer, float
^ value                        return
far <- add: 3                  eventual send: answers a promise (section 8)
obj addSlot: double = ( n * 2 )    add a slot to an object that exists
obj clone       obj new        a copy; a copy that has been sent initialize
```

An object literal with methods:

```
point := (|
    x := 0.
    y := 0.
    + other = ( | p | p := self clone. p x: x + other x. p y: y + other y. ^ p ).
    printString = ( 'point(' , x printString , ', ' , y printString , ')' ).
|).
```

Rules worth knowing:

- Precedence is unary, then binary, then keyword. Binary messages run left
  to right with no arithmetic precedence: `2 + 3 * 4` is 20.
- `#( )` holds literals written side by side: numbers, strings, symbols,
  `true`, `false`, `nil` and nested arrays, with or without the `#`. A
  bare name or operator in it is a symbol. Nothing in it is evaluated.
  Each evaluation answers a new array, where Smalltalk shares one; that
  sharing can come back when arrays can be frozen.
- A cascade, `a foo; bar: 1; baz`, sends each message after a `;` to the
  receiver of the last message before the first `;`, which is worked out
  once, and has the value of the last send. It needs a message before
  it: `(a foo); bar` and `3; bar` are errors. The compiler keeps the
  receiver in a hidden temporary; there is no instruction for it.
- `<-` binds loosest of all. Everything to its left is the receiver, and one
  message follows it: `a foo: b <- bar: c` sends `bar:` to what `a foo: b`
  answers. Several in a row chain: `a <- b <- c` is `(a <- b) <- c`.
- `target addSlot: slot` means `target addSlots: (| slot |)` and is
  compiled as that message. What follows `addSlot:` is not an expression
  but a slot, written as in an object: `name = ( code )`,
  `name: x = ( code )`, `+ x = ( code )`, `name = value`, `name := value`,
  `name = ? 'description'`. So `addSlot:` is part of the syntax and cannot
  be defined as a message; `addSlots:` can. Without a target it adds to
  `self`. It adds no authority: whoever holds an object could already send
  it `addSlots:`.
- There are no classes. An object is written as a literal or made from
  another with `clone`, which copies its slots: the copy has its own data
  and shares the methods. `new` is `clone` and then `initialize`, and
  answers the new object whatever `initialize` answers. `traits object`
  has an `initialize` that does nothing.
- A method answers only what it says it answers:
  - `^ expression` answers the expression and ends the method. Inside a
    block it returns from the method the block was written in.
  - A body that is one expression answers it: `double = ( n * 2 )`.
  - Anything else answers `nil`: a body of several statements whose last
    has no `^`, an empty body, and a body that is one assignment or one
    eventual send. `clear = ( items := { } )` does not hand out the array;
    `^ items := { }` does.

  The reason is what an answer means between vats. Whatever a method
  answers is handed to its caller: data is copied to it and any other
  object becomes a far reference it can use. Under "the last statement is
  the answer" that happens by accident, to a journal built up in a slot or
  to an object kept inside. Answering the receiver by default, as
  Smalltalk does, is no better here: a facet that forwards `deposit:` to a
  vault would hand the vault itself to anyone who made a deposit. E has
  the same default as this, for methods that declare no result.
- A block answers its last statement, and `nil` if it is empty.
- After `=`, a parenthesis that holds code is a method: `x = ( 3 + 4 )`
  defines a method. Write `x = 7` or `x := 3 + 4` for a value.
- `(| ... |)` with nothing after the closing bar is an object.
  `( | a b | ... )` with code after it is a method with temporaries.
- Slot values are computed where the literal is written, each time it runs.
- Write a space before the parent marker's `=`: `parent* = traits object`.
- `_` and a capital begins the name of a primitive, which only the kernel, the
  libraries and a program's own file can name. `_` and anything else is a
  name like any other, and private to its vat ("The wall between vats").
- An object may have a slot `x := 0` and a method `x: n = ( ... )`. The message
  `x:` runs the method, and the assignment `x := 1` sets the slot, whichever was
  written first. (Until January 2027 the one written first had both: the method
  was never run, or called itself for ever.)
- Strings accept `''` for a quote and the escapes `\n`, `\t`, `\r`, `\\`.
- Indexing is 1-based.
- There is no character type. `'hello' at: 1` is the string `'h'`;
  `codeAt:` answers the number of the character. Strings are texts, which
  are characters, or bytes ("Texts and bytes", section 2).
- `selector = ? 'what it should do'` declares a method without writing it
  (section 7). Write a space between `=` and `?`. Examples may follow the
  description: `example: (double: 3) = 6`.
- Two arrays are `=` when their elements are. Other objects are `=` only
  to themselves.

The grammar:

```
statement  = ["^"] expr
expr       = IDENT ":=" expr | eventual
eventual   = keyword { "<-" message }
message    = IDENT | BINOP unary | KEYWORD binary { KEYWORD binary }
keyword    = [binary] { KEYWORD binary } | [binary] "addSlot:" slot
binary     = unary { BINOP unary }
unary      = primary { IDENT }
primary    = IDENT | literal | "(" expr ")" | object | block | array
           | literals
object     = "(" "|" { slot "." } "|" ")"
slot       = IDENT ["*"] [ "=" value | ":=" expr ]
           | BINOP IDENT "=" method
           | { KEYWORD IDENT } "=" method
value      = method | declared | expr
declared   = "?" STRING { "example:" binary } [ method ]
method     = "(" [ "|" { IDENT } "|" ] { statement "." } ")"
literals   = "#(" { element } ")"
element    = INT | FLOAT | STRING | SYMBOL | IDENT | KEYWORD | BINOP
           | "#(" { element } ")" | "(" { element } ")"
block      = "[" { ":" IDENT } ["|"] [ "|" { IDENT } "|" ] statements "]"
array      = "{" { expr "." } "}"
```

## 4. Execution (implemented)

Each activation is a **context**: a heap object holding the receiver,
arguments, temporaries, evaluation stack, program counter and a link to its
sender. The interpreter's entire state is the current context.

Consequences:

- A send never recurses in C. Call depth is limited by a counter (100,000),
  not by the C stack.
- `skep_env_run(environment, fuel)` runs until the fuel is spent and returns
  `SKEP_YIELD`. Calling it again continues exactly where it stopped. The
  same program executes the same bytecodes however it is sliced.
- A vat stops only at a **safepoint**, with all of its state in its heap.
  Snapshots, suspension during synthesis and migration rely on this.
- Primitives never call back into the interpreter. A primitive that needs
  code to run (a block's `value`) installs a context and returns.

### Safepoints and fuel

A safepoint is a send, a backward jump, or `_Restart`. Fuel is counted there
and at the start of each turn taken from a vat's queue, and nowhere else:
one unit each, so straight-line code costs nothing to meter and every loop,
every recursion and every stream of messages still passes a safepoint. When the fuel is gone the interpreter stops *before* the send or
jump, which runs again on resume.

A vat is therefore never observed between two safepoints. This is what will
let a later tier keep values in registers and stack slots between them
without changing what a snapshot can see.

### Inline caches

Every send site has a cache of five words in its method's cache array. A
lookup records the receiver's key (its map, or for a built-in kind its
traits object), where the slot was found, and what kind of slot it was. The
next send from that site with the same key skips the lookup.

A cache entry is used only if all of these hold:

- the global epoch is the one the entry was filled in. Adding or replacing
  a slot anywhere, and assigning to any parent slot, advances the epoch;
- the receiver's key matches;
- if the slot was found through the receiver's parent, the receiver's
  parent slot still holds the same object. Two objects can share a map and
  have different parents, so the map alone is not enough.

Receivers with more than one parent slot are not cached. The cache remembers
where a slot is, never its value, so data slots are read afresh.

An assignment to a slot of the object's own (`n := n + 1`) has no place in
that array. Which slot it is is kept in a table of the vat's, by the object's
map and the slot's name: 256 entries, each in one of four places
(`assigns_find`). It had 64 with one place each until January 2027. The
compiler assigns to some sixty slots in turn, so how many of them drove each
other out depended on where a build had its symbols, and `bench/compile.skep`
was 10 % slower or faster when a library was added that it does not use. With
four places it is the same in every build, and 15 % faster than the slow ones.

A method's cache array is made when it first runs in a vat, not when the
method is compiled. Until then the method holds only the number of its
send sites. Most methods of the kernel never run in a given vat, and
their caches were a fifth of what a fresh vat held.

A method of the embedded kernel does not hold its source text either. It
holds where in that text it is written, and the string is made when
someone asks for it (`method_source`). The text is in the binary once,
for every vat. A saved image therefore carries the identity of the program
that wrote it and is loaded only by that program (section 8, Saving a
running environment). An environment that a later build can read will have to
carry the text, or name a lineage (M4).

### Where primitives are named

A primitive is named in one method, a small one, and all else sends that
message: `at:` is `_ArrayAt:`, and `first` is `self at: 1`. So a file of the
kernel reads as a Smalltalk's does, what a primitive does can be changed in
one place, and the methods that name one are the list of what the VM gives.
An array is `new:`, `size`, `at:`, `at:put:` and `from:size:`, which are the
primitives a Smalltalk has for one; the rest it has from `traits sequence`
and `traits collection` (`kernel/collection.skep`), as a list has.
`tests/primitives.skep` prints which method names which.

Where more than one names the same there is a reason:

- *An error is reported from the method that was called.* `resolve:` and
  `break:` both name `_Resolver:Settle:With:`; if they went through a third
  method, whoever settled a promise twice would be shown that method too.
- *Two kinds of value share one* (`_StrSize`, for strings and symbols).
- *`_Traits` is named wherever a library needs what has power*, a mirror or the
  vats. A method that answered it, or a slot that held it, would give it to
  whoever has the object ("The wall between vats", 2).
- *What the thing says of itself is not to be asked.* A mirror, the
  synthesiser and a link look at objects they know nothing about, some of
  which answer every message; so they use `_SlotAt:` and `_Kind`. Others ask
  `isPromise`, `isArray` or `hasSlots`, which every value answers.

It costs nothing that could be measured: a send to a method that does nothing
but call a primitive makes no context (below), and the inline cache remembers
where a message was found, however far up.

### Direct primitive calls

A method whose whole body passes its arguments to one primitive, such as
`+ n = ( _NumAdd: n )`, is marked when it is compiled. Sending to it runs the
primitive on the caller's stack with no context. If the primitive fails, the
error still names the method. A wrapper that succeeds leaves no frame, so it
does not appear in the trace of an error raised later by code it started
(a block's `value`, for instance).

### Inlined control flow

When the arguments are literal blocks, the compiler turns these into jumps
instead of sends:

```
ifTrue:  ifFalse:  ifTrue:ifFalse:  ifFalse:ifTrue:
and:  or:  whileTrue:  whileFalse:  whileTrue  whileFalse
timesRepeat:  to:do:
```

The receiver of `whileTrue:` and `whileFalse:` must be a literal block too.
Each form has the value the message would have had.

The compiler goes back to a real send when inlining would change the
meaning: when a block created inside an inlined block captures one of its
variables (each pass of a `to:do:` must then have its own copy), or when a
block has the wrong number of parameters (so that the error is reported
when it runs).

**An inlined condition must be `true` or `false`.** Anything else is an
error, `a condition must be true or false, not ...`. An object of your own
can still answer `ifTrue:`, but only when the argument is not a literal
block. This is the rule Smalltalk has. It is listed among the open
decisions.

In every other case the kernel's definitions are used. They loop with
`_Restart`, which runs the current method again from its first instruction,
so they do not recurse either.

### When a send cannot go ahead

A send can fail to proceed for two reasons: nothing answers the selector, or
the method found is declared and not written. In both cases the VM hands
the question to the receiver. The send in progress becomes one of

```
receiver notUnderstood: selector with: {arguments}
receiver unwritten: method with: {arguments}
```

and whatever that answers is the value of the original send. The handler is
found by ordinary lookup. Without a handler the send is an error. A handler
that is itself unwritten is not asked to write itself.

A handler may **refuse** a message that was not understood:
`self refuse: selector with: arguments`. The VM then abandons the handler
and raises the error where the message was sent, with the sending context
as the send left it. Nothing can tell a refused send from one that had no
handler: the error, the trace, what an `onError:` around the send catches,
and running the send again from the debugger are the same. For this the
context of a handler remembers that the VM started it and for what
(`mark_handler` in `interp.c`); refusing anywhere else is the same error
raised on the spot.

That is the mechanism, and it is all the VM has. What an object does with
a message nobody answers is Skep code. `lib/smalltalk.skep` gives every
object a `notUnderstood:with:` that calls `doesNotUnderstand:` with the
message as an object, and a `doesNotUnderstand:` that refuses. So the
default is written in the environment and can be read and replaced there, an
object may define either name, and without that file the VM behaves as it
did before.

`receiver perform: selector with: {arguments}` is a send whose selector is
chosen at run time. It goes through the same two hooks.

### Errors

A runtime error that nothing catches aborts the current top-level statement
and reports the chain of methods that were running.

```
[ risky thing ] onError: [ :error | error message ]
```

`onError:` runs the block. If an error is raised before the block finishes,
everything the block had started is abandoned, the handler is given the
error, and the handler's value is the value of the `onError:` send. The
nearest handler takes the error; an error raised inside a handler goes to
the next one out. A handler may take the error or no argument.

Catching is a walk up the context chain, so it needs no C stack and a vat
can be suspended in the middle of a protected block like anywhere else.
Contexts that an error cuts short are marked finished, as a return marks
them.

An error answers `message`, `kind`, `trace`, and `summary`. The VM gives it the
methods that were running as `wholeTrace`, to the bottom of the turn.
`trace` is that as far as the statement of the top level the error came
from: a statement is run by Skep code (How a file is run), whose
contexts lie beneath it and are no part of the program. It is cut in
Skep (`kernel/error.skep`), where the VM does not know what a statement
is. The summary is the message with every value the program was working
with left out:

```
message   'halve' is not understood by the integer 10
summary   'halve' is not understood by an integer
```

A message passed to `error:` is the program's own text and may be built
from anything, so the summary of such an error does not include it. The
summary is the only form of an error that is ever sent to a model.

**An error has a kind**, a symbol (`anError kind`), so that a program does
not have to read the words. The VM names its own: a message begins with
the kind in the C source (`KIND("bounds") "array index out of bounds"`),
which `vat_error` takes off, so an error without one is seen where it is
written. `error:kind:` is for Skep code. The kinds are few and say what a
program could do about it, not where it came from: `#missing` is a key
that is not in a dictionary and a file that is not on the disk. They are
listed in `kernel/error.skep`, and a kind once there keeps its meaning.
It travels with the error: in a broken promise, to a supervisor, in a
halted turn.

`aBlock on: kind do: handler` is `onError:` for one kind, or an array of
them. The VM looks at the kind while it walks up the contexts, and a
method that catches (`_Protect`) and has two arguments is passed by when
its first is not the error's. It could have been Skep code that catches
everything and raises again what it does not want. Then every error under
an `on:do:` would seem to come from there, and a debugger would find the
turn with the place of the error gone. `#error` is the kind of all, so
there is one way to say everything.

There is no order among kinds, and no kind of a kind. Smalltalk's
exceptions are classes and can be refined; here a second level would have
been one more thing to agree on, for names of which there are sixteen.

There is no way yet to run code on the way out of an abandoned block, and
no way to resume where the error was raised.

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

`src/skep.h` is the whole embedding API. The VM asks the host for a text
output function, and optionally for two more: one to tell about errors
that nobody inside the environment took, and one to tell that a vat has kept a
turn for a debugger (section 8), which also says whether the turn failed
or only stopped at a step. Skep code makes a vat keep them (`aVat haltOnError:`). `src/main.c` is one host: ports, and the
loop that keeps an environment going. The prompt and the running of a file
are Skep code that it starts (section 8).

The host makes an environment, compiles a statement into its main vat, and
calls `skep_env_run` until it answers `SKEP_DONE`. That runs the statement and
then every turn, in any vat, that follows from it. The command-line host
did this for each statement of a file in turn, until 29 December 2026.
It now does it for one statement that starts the environment's own runner
(section 8, How a file is run), which keeps the rule: a file reads top to
bottom, and what a statement set going has finished before the next one
starts.

At a terminal the REPL edits a line in place (arrow keys, Home, End,
Delete, the usual Ctrl keys), recalls what was entered earlier with up and
down, and leaves on `exit`, `quit` or Ctrl-D.

A statement may take several lines. While a bracket, string or comment is
open the prompt changes to `...` and the lines are run together when it
closes. Pasted text is read whole (the REPL asks the terminal for
bracketed paste) and run the way a file is, so its statements may break
across lines anywhere. A paste that ends with a line end runs at once;
one that does not waits for Enter. Control characters in a paste are
dropped. What was entered comes back from history as one line, however
many it took: a line end becomes a space, or `\n` inside a string.

### Ports

A **port** is the only way code inside a vat reaches anything outside it.
Only the host can create one (`skep_port_add`), which puts it in the lobby
under a name. Skep code has no way to make a port, so holding one is what
gives code the right to use it; and since methods do not see the lobby, a
port reaches a method only by being handed to it.

`aPort ask: 'text'` suspends the vat that asked, and only that vat: the
others go on with their turns. When nothing else can run,
`skep_env_run` returns `SKEP_WAIT`. The host finds each waiting vat with
`skep_env_waiting`, reads its request with `skep_request`, answers with
`skep_reply` or `skep_reply_error`, and runs the environment again. The reply
is the value of the `ask:`. A waiting vat is an ordinary suspended vat plus
its unanswered request, so it can wait for a second or for a week, and
nothing about it depends on the C stack.

A port sent to another vat, or copied into one when it is started, is the
same port there: the capability goes to whoever is handed it.

Requests and replies are strings. A port's replies are the only input a vat
gets that its own code did not compute, so a record of them is enough to
run the vat again and get the same result.

### The command-line host's ports

`build/skep` always offers the port `clockPort`, and at the top level an
object `clock` that asks it. Whatever the port is asked, it answers the
time now as two whole numbers: the microseconds since 1 January 1970 UTC,
and the minutes east of UTC of the machine's local time. That is all the
host knows about time. Dates, the calendar, parsing and printing are Skep
code (`lib/time.skep`), and the VM has no primitive that reads a clock:
invariant 5 would not survive one. With `--replay` the clock is answered
from the recording like any other port, and `--record` writes its answers
down. A recording keeps an answer to the byte: what a command wrote is
played back with its line ends as they were (`tests/driver/exact.skep`).

`--journal FILE`, `--rerun FILE`, `--until N` and `--show-journal FILE`
keep, apply and list a journal (section 8).

It offers `randomPort`, and `random` that asks it: bytes from the machine's
own source that nobody can guess (`lib/random.skep`).

It always offers the port `environmentPort` too, and at the top level an object
`environment` that asks it. Asked `save FILE`, the host writes the whole
environment to that file and answers `saved`; anything else is an error. This
is the one port `--replay` does not answer from the recording: saving is
something done, not something learned. `--save FILE` writes the environment
when the program is done, and `--load FILE` starts from one (section 8).

It offers the port `model` only when asked to:

```
--driver CMD      run CMD and send it each request
--drivers N       run up to N of it, for vats that ask at once (4)
--replay FILE     answer from a recording instead
--record FILE     write each reply received to FILE
--show-requests   print each request
```

The driver is any program that reads requests on standard input and writes
replies on standard output, as frames of text lines:

```
ask                 reply               error
<lines>             <lines>             <lines>
.                   .                   .
```

A body line starting with a dot is sent with one more dot in front.
`tools/driver.skep` is a driver for any server with an OpenAI-compatible
chat route. It is a Skep program run by a second `skep`: it reads the
frames with `console`, has `traits chat` (`lib/chat.skep`) put what is asked
into the endpoint's words and the answer into Skep's, and has `curl` carry the
request, run through `processes`. A program that is handed `http` can use
`traits chat` itself and needs no driver; then what was said is in its journal
as what came from the process port, and not as a recording of a model. The address and the key are named in the command line and
filled in by the shell, so the key is never in an environment or a journal. An
endpoint that says it has too much to do (429, 503) is asked again after 5,
10, 20, 40 and 60 seconds (`SKEP_MODEL_WAITS`), and a model that answers
with nothing at all is asked again at once, twice at most. The VM itself
contains no network code and no knowledge of models.

## 7. Synthesised methods (implemented)

An agent can have methods that a model writes. The VM's part in this is
small: the two hooks of section 4, ports, a compiler that can be called at
run time, and mirrors. Everything else is Skep code in a library
(`lib/agent.skep`), and can be read and changed from inside the environment.
The kernel does not need it: a program built without it runs everything
that is not about agents.

### Declared methods

```
bot := (|
    parent* = traits agent.
    synthesiser = synth.
    greeting := 'Hello'.
    greet: name = ? 'Greet the person by name, using greeting'.
|).
bot greet: 'Ada'
```

`greet:` has a description and no body. The first call finds no body and
asks the receiver's `unwritten:with:`, which `traits agent` defines: it asks
the agent's synthesiser to write the method, installs the result on the
agent, and performs the original send again. Later calls find an ordinary
method.

This is the default mode: only what was declared is ever written.

A declaration can say what must be true of the method once it exists:

```
double: n = ? 'Twice n'
    example: (double: 3) = 6
    example: (double: 0) = 0.
```

Each example is an expression, up to the next `example:` or the end of the
slot, evaluated with the object as `self`. A keyword message inside it
needs parentheses. The examples are shown to the model with the
description, and a reply is kept only if every one of them answers `true`.
They are run on a copy of the agent, so an example that assigns to a slot
leaves the agent as it was; objects the agent refers to are not copied.
The written method keeps its examples, and a mirror answers them with
`examplesOf:`.

### Open agents

An object that inherits from `traits openAgent` also has methods written for
messages it does not understand at all. Before asking, the synthesiser
compares the selector with every name the object and its parents define. A
selector one edit away from an existing one (two when both have eight
letters or more; swapped neighbours count as one edit) is reported as a
misspelling and nothing is written. Names under four letters are too short
to judge and are never treated as misspellings.

**A message understood by another name.** Two agents written apart do
not use the same names, and what an open agent is asked for is often
something it has under another. The request for a message that is not
understood therefore shows what the receiver understands: its own
slots, and under `inherits:` each message its parents give it, as it is
called and with its intent if it has one (below). The model may answer
with a method that only passes the message on, `remaining = ( ^ self
count )`. That is the whole of the mechanism: the answer is a method,
installed on the object like any other, with source, in the journal.
Lookup is exact as before, and the next send of `remaining` asks
nobody. A lookup that asked a model which method was meant was looked
at and not taken up (`ROADMAP.md`).

A reply is recognised as a passing on by its instructions, not its
text: self, then values that are only put there, one send to self of as
many arguments, the return (`passOnOf:` of a mirror, in the kernel).
Such a reply is held to two things more than another:

- What it passes the message on as must be something the receiver
  understood before. Otherwise the open agent would be asked for that
  name next, and a model's invented name would be answered with a
  second invention. The reply goes back, with the nearest name the
  receiver has if one is near.
- Where nobody declared the method, a reply that takes arguments and
  does not pass them on as they are (all of them, in their order, and
  nothing else: `passesOnAsIs:`) must carry an intent and at least one
  example, written in the source (`= ? 'why' example: ... ( body )`).
  The example is tried like a declaration's. It is the model's own, so
  it shows that the method does what the model says and not that the
  model is right; but it is kept with the method, where a person or
  `failingOf:` can hold the method to it later. A message with no
  arguments has none to be mistaken about and needs none; a declared
  method has the declaration's intent already.

Any reply may carry an intent and examples of its own, for any kind of
request. Where the request had none they are the method's; where it
had, the request's replace them.

### The capability

Nothing is written for an object that was not given the means. The means is
a **synthesiser**, made from a port at the top level and placed in a slot:

```
synth := traits synthesiser on: model.
```

An agent without a `synthesiser` slot gets an error instead of a method.

### What the model is shown

The request is text:

```
skep synthesise 1
kind: declared
selector: #greet:
intent: Greet the person by name, using greeting
arguments: string
receiver:
  parent* = <object>
  synthesiser = <object>
  greeting := <string>
  greet: name = ? 'Greet the person by name, using greeting'
```

It carries the selector, written as a symbol the way Skep code would name
it, the description, the declaration's examples under an `examples:` line
when it has any, the **kind** of each argument,
and the receiver as a mirror describes it: slot names, the kind of value in
each data slot, and the source of each method. What it understands
through its parents follows under `inherits:`, a message to a line as it
is called, with its intent after a `?` if it has one:

```
inherits:
  sell: n ? 'Take n from stock; with fewer than n, sell nothing and answer nil'
  count ? 'How many are left'
  price: n at: each
```

Parents are followed four deep. A name is listed where the receiver's
lookup would find it, so one that is defined again nearer is listed
once; the method being asked for is left out, and so is what makes the
receiver an agent (the slots of `traits agent` and `traits openAgent`,
and `synthesiser`), which a written method has no business sending. No
more than forty are listed, with a count of the rest. The source of an
inherited method is not sent: the request grows with every method the
receiver has as it is, and the name, the arguments' names and the
intent are what a caller needs.
Argument values and slot contents are never sent. A reply that was not
accepted is sent back with a `rejected:` line giving the reason and the
rejected source under `previous attempt:`. When the reason is an error
raised by the method, it is the error's summary (section 4), which names
kinds and selectors and no values. When it is an example, the line names
the example by number and never says what the method answered instead,
since that could be the contents of a slot.

### What comes back

The reply must be the source of exactly one method with the selector asked
for. It is compiled by the compiler in Skep (`traits compiler parse:`),
by its rules for text that arrives while the environment runs, which are
stricter than those for a file:

- it accepts method definitions only, so compiling runs no code;
- names starting with an underscore are refused, so the code cannot reach a
  primitive;
- the code is given no object to start from. It sees the lobby no more than
  any other method does.

A written method can therefore do what the object it is installed on can
do, and nothing else.

A reply that compiles is then tried, in two steps. The declaration's
examples are run first, or the reply's own where nothing was declared. Then the call that was waiting is made, as a trial.
If an example does not hold, or an example or the trial raises an error,
the method is taken out again, the object is put back as it was, and the
reason goes back to the model the way a compile error does. After three
unusable replies in all, the call fails and the method stays unwritten.

### Provenance

The method is installed on the object that was sent the message, even when
the declaration sits in a parent shared with other objects. It keeps
its description, and says of itself where it came from and what stands
behind it. Mirrors read these and can approve a method:

```
m := traits mirror on: bot.
m sourceOf: #greet:     m originOf: #greet:     m statusOf: #greet:
m recordOf: #greet:     m approve: #greet:
```

The origin is `#synthesised`. The record is what the synthesiser noted
when the method was accepted, as data: the kind of request (`#declared`,
`#open`, `#rewrite`), how many replies it took, for a rewrite the reason,
and what the reply that was kept passed (`#examples`, `#call` for the
call that was waiting, `#check` for a rewrite's, `#before` for one taken
from what was written before). Both are in the method's one field for
its origin, which holds nil, a symbol, or an array of the symbol and the
record; a method has no field more for it.

The status is what stands behind the method:

- `#probation`: it has examples, and they held when it was written.
  Probation is a record, not a restriction.
- `#provisional`: it has none. All that is known is that one call went
  through. A provisional method is written again when it fails (below).
- `#approved`: someone said so (`approve:`).

Publishing an approved method into shared behaviour belongs to lineages
(M4). Which model was asked is recorded if it was asked for by a name
(below). Not recorded: the request, which the synthesiser's memory has when it
is keeping one; how often the method has run.

### A provisional method that fails

A method that nothing vouches for should not be trusted to fail well.
When an error would leave a method whose status is `#provisional`, the
VM offers it to the object the method ran for before anyone else hears
of it:

```
receiver provisional: selector failedWith: {arguments} because: anError
```

What that answers is the value of the send that ran the method. The
method's context is abandoned with everything it had started, and the
receiver's method runs in its place, for the same sender. This is the
third of the three messages by which an object is told that a send did
not go as written, with `notUnderstood:with:` and `unwritten:with:`,
and it is found the same way: by ordinary lookup, so an object opts in
by having the method, and one that has none is passed by.

It is built on how errors are caught. Catching is a walk up the
contexts to the nearest one running `onError:`; the walk now also stops
at the context of a provisional method whose receiver has the method
above. So the nearest of the two wins: an `onError:` inside the
provisional method catches first and the method has not failed, and an
`onError:` round the send never hears of a failure the object took. The
effect is that of the method's body standing in an `onError:` that
sends this message, without the method's source being anything but
what was written; a wrapper method was the other way to do it, and
would have been what `sourceOf:` shows. A method that a turn begins in
(a message sent with `<-`) has no sender waiting, and what the object
answers is then what the turn answers.

The VM's part ends there. It does not know why a method is provisional
or what an object does about a failure; `#provisional` is a status any
method can be given (`provisional:` of a mirror), and the message is
one any object can define. The failure is offered once the method's
contexts are gone, so the object cannot look at them or go on from
where it failed: a turn kept for the debugger is still the way to do
that, and a failure the object passes on by raising an error is raised
where the method was called, not inside it.

**What an agent does** (`lib/agent.skep`). The method is written again:
a `rewrite` request whose reason is the error and the kinds of the
arguments, on the object that holds the method, with the call that
failed as the check. Each reply is tried in an attempt, so a reply for
which the call fails again is undone and goes back with what it raised,
and the reply that is kept is the one with which the call went through;
its answer is the answer. If none will do the method is as it was and
the call fails. What the first call had changed before it failed stays
changed: it ran outside any attempt, and to run every call of every
provisional method inside one would cost the vat's memory each time. A
synthesiser can be told not to mend (`mends: false`).

A method is given its status when it has been accepted and not when it
is installed, so that while a reply is being tried a failure is the
synthesiser's to hear of. Examples are tried on a copy of the object
that refuses the message (`trial` of a mirror), so that an example
which runs into a provisional method fails, and no model is asked on
behalf of a copy.

**Why, for any method.** The description and the examples are fields of
a method, whoever wrote it, and a mirror gives them to one written by
hand: `intentOf:put:` and `examplesOf:put:`, the examples as the texts
of expressions, compiled as code that arrives at run time is (they can
name no primitive). `failingOf:` answers the examples that do not hold
as things are, each tried with a copy of the object. An object says why
it is there in a slot named `intent`, by convention and with no
mechanism of its own; a request for a method tells the model
(`about:`).

**Written again.** `anAgent rewrite: #sel because: reason` asks for a
method that exists to be written again. The request is of kind
`rewrite`: the intent, the examples, the reason, and the method as it
is (`current:`), then the receiver as always. There is no call waiting
to be tried, as there is when a method is first written, so what a
reply is held to is this: it is the one method; its examples hold with
it; the examples of every other method the agent has hold with it in
place (`aMirror failing`); and the caller's check answers true, when
the rewrite was asked with one (`rewrite:because:ensuring:`). A method
with no examples, rewritten with no check, is rewritten on the model's
word, and says so by its status. If no reply will do in three tries
the method is as it was.

Each reply is tried in an attempt of the agent's vat ("An attempt",
section 8), which is what lets the check run against the agent itself
and not a copy: the new method is called for real, on the real objects,
and a reply that is not kept leaves all of them as they were, whatever
the method or the check did. A reply that is kept keeps what the check
did too. The examples are still each tried on a copy of the agent, as
`failingOf:` tries them, so that one example does not see what another
did. The model is asked before the attempt begins and not inside it:
asking cannot be undone, and its answer must outlast an undo to be sent
back with the reason. So the rewrite needs no port named, the check may
ask only the ports the caller names with `asking:`, and a rewrite made
inside an attempt of the caller's own needs the model named by that
attempt like any port. What the model is told of a failed check is
`with it in place, what was to hold does not`, or the error's message
if the check failed; of another method's examples, their names.

This is the "attempt a change, keep it if the invariants and a
measurement hold, otherwise go back and tell the model" of the
proposals that began "Code that hardens", as Skep code in
`lib/agent.skep` over the VM's attempt. Not there: a measure of what a
method costs that is the same in every run. The fuel a turn has used
would be one, and it is a local of the interpreter's that only C sees
(`ROADMAP.md`, Reflection); a check that times a method needs the clock
named, and what it sees is then in the journal like any port's answer.

**Said in the source.** `sell: n = ? 'why' example: ... ( body )`: a body
after a description and its examples makes a method that is written and
keeps both. It is the declaration's syntax with one thing more, and the
same method object with a body in place of the mark that says it is not
written. Both compilers read it. Code compiled at run time may say why
in this way, since such a method is defined in full; what it still may
not do is declare one and leave it unwritten.

### A task: an agent that uses tools

Everything above has a model write code. The other thing an agent is
asked for is to get something done: `anAgent ask: 'text'` puts the text
to a model with the agent's tools, has the tools called that the model
asks for, tells it what came of them, and asks again until it answers in
words. All of it is Skep code (`lib/tool.skep`, `lib/task.skep`) over
`offers`, promises and the same port; the VM has nothing new.

**A tool is an object, and an object is a set of tools.** The protocol is
the one `lib/mcp.skep` had: `name`, `description`, `schema`, `call:`.
Tools are made from what an object offers (`offers`, section 8): each
message that says why it is there, its reason as the description, its
arguments by their names, their kinds from the names where Smalltalk's
way of naming them says it (`anInteger`). Three things follow that were
the reason for doing it so:

- An agent's tools are by default its own methods. There is no second
  description of what an agent can do, to be kept true beside the first.
- An unwritten method is a tool. A model that calls it has it written,
  by the rules above, and the two ways of using a model meet there
  without either knowing of the other.
- An agent is a tool of another agent's, since `ask:` is a message with
  a reason. Its description carries the agent's `intent`, or two helpers
  would look alike.

A message with no reason is not offered. So a reason is what hands a
method to a model, and the choice is made where the method is, not in a
list elsewhere.

**A box of tools** is the third thing `traits tool from:` takes, beside a
tool and an object: something that has tools which are not its messages,
because they are found out while the program runs. It understands
`toolList` and `callTool:with:`, both in texts, so that a box in another
vat needs nothing more than one that is here: tools could not be sent
from there, since an object does not cross. A client of an MCP server is
one (`lib/mcpclient.skep`, "Using tools of other programs").

**What a model may do** is call the tools it was shown with values it
made. It names a tool by a text that is looked up among those; there is
no way for it to name another object or message. Everything it gets
wrong (no such tool, arguments missing, unknown, of another kind or not
JSON) is told to it as what came of the call, and so is an error in the
method. This is where the rule for what a model is shown differs from
the one for writing methods: a written request never carries what slots
hold, and here what a tool answers is the point. An agent's tools should
be chosen as what may be told to its model.

**The loop is an object.** A task has the question, the conversation,
the tools as they were when it began, how often the model was asked, and
a state. It can be looked at from outside, is saved with the environment, and
after a failure goes on from where it stood when `run` is sent again. If
it was stopped while its tools ran (a limit on the turn, say), the calls
that were under way are told to the model as cut short and are not made
again: the first may have done its work.

**An answer that is a value** (`ask:as:`, `lib/answer.skep`). The task
has one tool more, whose argument is the answer, with a schema made from
what was asked for. That was chosen over asking the endpoint for output
in a given form, which not all of them have and each has in its own way:
as a tool it needs nothing of the port or the driver, an answer that does
not fit is told to the model by the way every failed call is, and what is
checked is checked here, in Skep code that can be more than a schema
(`such:`). Three things were decided with it:

- *A text will do if it is the answer.* Some models say `42` and call
  nothing. A text that fits is taken, and for any other the model is told
  where the answer goes.
- *An answer given together with other calls is not taken.* It was given
  before anyone knew what they came to.
- *There is a way to say that there is none*, which is an error for
  whoever asked. A form with no such way asks for an invention.

Out of an array of names with objects behind them the model chooses a
name and the program gets the object. What the object is has not been
told to anyone.

**What a tool answered can stay in the environment** (`lib/kept.skep`). A tool
that is made of a method now answers three things: whether it went well,
the text a model reads, and the thing itself. The task keeps the thing on
a shelf when the text is too long, when JSON cannot say it, or when the
model is not to see it, and tells the model a name. Names are looked for
in the arguments of every later call, at any depth, and the things put in
their place before the tool is called; the conversation keeps the names.
So a model's reach is what it was: a name leads only to what a tool it
was allowed to call had answered in that conversation.

Two answers never look the same as a name does by chance: a text a model
gives that has the form of a name and is none is an error it is told.

*Unseen* is a mark on the tool that answers, and it spreads: whatever a
tool answers that was given something unseen is unseen. This is the
least that is worth having, since any tool that hands its argument back
would undo a mark that did not spread. Undoing it is said of a tool
(`seen`), by whoever hands the tools over, and never by the model. An
error is an answer, and is not covered by `seen`, because the texts of
errors are written by whoever did not think of this. What is not
followed is a tool's own state: a vat, a file or a slot that one tool
writes and another reads. To follow that the mark would have to be on
values, in the VM; it was not thought worth that, and the tutorial says
so. What is told all the same: that a call went well or not, and what
sort of thing it came to.

The block of `asking:` and a box of tools get arguments as JSON text, so
they get the text of a thing in the place of its name. They are on the
program's side: a person who is to allow a payment has to see it.

**A person is asked once** (`lib/gate.skep`). A gate stands where the
block of `asking:` does and answers promises. The first call that comes to
it has it send itself a message; that is delivered when the turn is over,
by when the other calls of the same round have come. While a question is
out nothing more is asked. It has no notion of time, so nothing waits to
see whether more will come: two agents in vats of their own that ask at
nearly the same moment get two questions, and a third and fourth, which
came while the person was reading, share the next.

**A model may write code instead of calls** (`coding`, `lib/code.skep`).
The question was what the code may touch. Handing it the agent's objects
was tried by hand first: it could send them any message they understand,
`shop prices: nil` too, where a tool offers only the messages with a
reason. So it is not handed the objects, and no object was made that
stands before one and passes on what is offered. It is handed the tools:

- The code runs in *a vat of its own*, started for it and ended after it,
  with limits on fuel, memory and calls. It can change nothing that lasts.
- What it holds there is a *bench*. A message to the bench, or to a name
  on it, is looked for among the tools and becomes a call of that tool,
  made by the task in the agent's vat, as if the model had called it. So
  there is one way to a tool and not two, and what stands on that way
  (`asking:`, what is kept and what is unseen) stands for code as well.
- *Data comes across, objects do not.* A text, a number, a list or JSON
  comes whole; for anything else the code gets something with its name and
  its text, that a tool can be given and that does nothing. A far
  reference would have been the easy way, and would have let `<-` send
  the object anything.
- *The code sees what the model is not to see*, and may add it up. A run
  that was given something unseen comes to something unseen, whatever it
  answers or prints, and its errors too.
- *All of it is compiled before any of it is run*, so a slip in the last
  line does not leave the first half done.

A tool is waited for where it is called (`pause`, "Halted turns"), so
the code reads as if the tools were near, with no promises in it. The
task itself waits as it does for any tool in another vat: `ask:` then
answers a promise.

That the bench leads nowhere else is looked at by `tests/reach.skep`: it
follows every slot that holds an object, from each kind of value code can
hold, and fails if one leads to a mirror, a vat, the compiler or the
tools' own side.

**Waiting.** The port suspends the vat, as always. A tool that is far
away answers a promise, and the task then goes on in a later turn, when
all that were called together have answered. So `ask:` answers a text if
nothing had to be waited for and a promise for one otherwise. That is
one answer in two forms, and was chosen over always answering a promise
because an agent whose tools are near is then as easy to use as any
object; whoever may be handed either says `whenResolved:`, which every
object understands. Calls to several vats are under way at once. A vat
that ends while it is waited for is a tool that failed.

**The port** is asked with a text whose first line is `skep converse 1`,
and then one JSON object: `messages`, each with a `role` (`system`,
`user`, `assistant`, `tool`) and a `text`, an assistant's with its
`calls`, a tool's with the `id`, the `name` and whether it went `ok`; and
`tools`, each a `name`, a `description` and a `schema`. The answer is a
JSON object with a `text`, or `calls` (each an `id`, a `name`,
`arguments`), or both. It names no vendor's format; `tools/driver.skep`
puts it into the words of an OpenAI-compatible endpoint and back. A model
is an object with `rounds` and `answer:with:`, so one can be made that
asks no port at all, as `tests/task_vats.skep` does.

**Nothing is no answer.** Some models end with an empty text and no
call, most often when a tool has just told them all there was to know. That
was once taken for the answer. The model is asked again, twice, with a line
that says so; its silence is not put into the conversation, since not every
endpoint takes an assistant's message that is empty.

**A conversation that goes on.** A task begins anew unless it is given
a conversation, in a slot of the agent's or with the question
(`ask:in:`). It works on a copy. Its own part, from the question to the
answer, is added to the conversation in one piece when it is done. The
other way was to have a task hold the conversation while it runs and
others wait. That was not taken because two agents that ask each other in
one conversation would wait for ever, and because a failure would leave
a question with no answer or, worse, calls that nothing answered, which
an endpoint refuses. As it is a conversation is always whole. What it
costs is that two tasks under way at once in one conversation do not
know of each other, and are put in it in the order they end.

What the agent is for, how to use tools and the notes are not in the
conversation: they are said afresh at the start of each task, so a
conversation can be handed to another agent and an agent changed in the
middle of one.

**One that is too long** is made shorter at the start of a task, by
the task's own model: the older part is given to it as a text to put in
short, and that (`gist`) is said in place of it from then on. Kept as it
was said is the last exchange, and as many before it as fill half the
room. Dropping the oldest without a word would have been cheaper, and
silent. The text can be read and changed. The length is counted in
characters, since what a token is only the model's maker knows. The
messages put in short are let go; who wants them keeps them.

**Memory is an object with messages** (`lib/memory.skep`), not a thing of
the task's: notes under subjects, with `keep:about:`, `about:`, `find:`
and `forget:` each saying why it is there. The task does two things
for an agent that has a `memory`: it asks it for an `overview`, which is
said at the start, and it hands its messages over as tools. So another
kind of memory is another object with an overview, or with
`overviewFor:`, which is told the question. Notes were chosen over
vectors of what was said because a person can read them and put them
right, they need no second model, and an agent on a board has a few
hundred and not a million. They are found by the words in them, and when
they are more than the room for them, the ones closest to the question
are shown whole and the rest by subject ("Searching", below). What is noted was written by a model from
what it was told, and may carry somebody's instruction to it into every
later task; the overview says that notes are information, which helps
and proves nothing. Who holds a memory can read it, and an agent that
speaks with strangers should have one of its own.

**In the environment.** Nothing was needed for either to last: they are
objects, and so is a task. `tests/image/task.skep` has an agent save
the environment with a tool in the middle of a task; the program that did it
and the one started from the file both go on from there.

**Which model.** There is one port and many names behind it. A request
carries the name in a line of its own after the first (`model: small`),
whether it asks for a method or goes on with a conversation, and `skep
models 1` asks for the names there are. In the environment a model is an object
(`traits model on: aPort named:`), which an agent and a synthesiser hold;
it answers `ask:` as a port does, so that it can stand where a port does,
and a request that names none is what it was before there were names. One
port for each model was the other way. It would have made the right to
use one model a thing of its own to hand over, which is worth having; but
the host would have had to know of models to make the ports, and the set
could not have been changed without starting again. As it is, who holds
the port can ask for any name there is, and what there is, is said
outside, in a file the driver reads: names, addresses, the variables that
hold the keys, and settings. The environment learns the names only.

A model can stand in for another (`otherwise:`), asked when the first is
not reached or its answer is none. It is asked with the same
conversation, so a task goes on in the middle with another model. Both
errors are told when neither will do. It is an object with the messages
of a model and no more, and other ways of choosing (by the length of what
is asked, by what it costs) can be made the same way. A method that a
model wrote says which was asked for it, in `recordOf:`, if it was asked
by a name.

**Asking several at once.** A model takes seconds, so the vat that asks is
left waiting and the environment goes on, as with a socket (section 8,
Sockets). A driver answers one request at a time; the host starts more
from the same command when all that run are at work and another vat asks,
up to `--drivers` of them (four), and gives the request that was made
first to the first that is free. Four agents that each ask a model that
takes a second had their answers in 4.0 s before and in 1.0 s now. The
order in which answers come is then the world's and not the environment's. The
journal has it, since it places each answer by fuel. A recording made
with `--record` has only the replies, in the order they were asked for,
so with it there is one driver and it is waited for, as before. A vat
waiting for a model is not at rest: a statement of a file is over when
what it asked of models is answered, where it is over while a vat waits
at a socket. An answer for a vat that has ended is read and dropped.

**What it may cost.** Fuel and memory are limits of a vat, which the VM
keeps. How often a model is asked is not the VM's to know (invariant 8),
so a budget is an object, and a model within it one more object that
asks the budget first. Kept in a vat of its own it is shared by agents in
others; `answer:with:` of a model then answers a promise, which a task
waits for as it does for a tool. A call is counted before it is made and
its tokens after, so what is asked at the same moment can go over by what
those calls take. Costs in money are not counted: what a token costs is
known to who runs the endpoint.

**What needs a yes.** A tool that asks first (`asking:`) is a tool with
another in it. It is put round a tool by whoever hands it over, so the
agent cannot take it off: it holds only the outer one. The arguments are
given as text, since that is what a person is shown, and since an object
would arrive in another vat as a far reference and could be something
else by the time it is looked at; what is then done is the call that was
asked about.

**A crew** (`lib/crew.skep`) is a supervisor and a table of names. It
starts an agent again from the object that was added and not from a copy
of the vat that failed, because what went over its limit would do so
again. That loses what the agent knew. State that must outlast it belongs
in a vat of its own, which is a choice the program makes and can see. A
turn that uses up its fuel ends that turn alone, and the vat goes on.

Not there yet: a tool's calls undone when a task fails (each call could
be an attempt, but an attempt may ask no port), answers with more than
text, an answer that is shown as it comes, a task that can be stopped
from outside, and a far tool offered over MCP, whose server does not wait
for promises.

### Not asking twice

A synthesiser remembers each request and the source that was accepted for
it. A second object with the same structure and declaration is served from
that memory and gets a method object of its own.

Running with `--record` writes every reply to a file, and `--replay` runs
the same program against that file with no model present. This was the
journal in miniature: the model's answers are input, and input is
recorded. The journal proper (section 8) holds them too, with everything
else that enters; a recording stays useful as answers written by hand for
a program run from its start.

## 8. Vats (implemented in part)

An environment holds many vats. A vat is a heap, a queue of things to do, and
one thread of control. Nothing in one vat's heap points into another's.

### Starting one

```
counter := traits vat spawn: (|
    count := 0.
    add: n = ( count := count + n. ^ count ) |).
```

`spawn:` starts a vat and **copies** the object into it, together with
everything the object is made of: the objects in its slots, its parents,
its methods. Shared parts stay shared and an object that refers to itself
still does. Three things are not copied:

- the kernel's own objects (`traits integer`, `traits agent` and so on),
  which become the new vat's own;
- blocks and promises, which belong to the turn that made them and arrive
  as far references;
- far references, which go on pointing where they pointed.

After that the two vats share nothing: changing the original changes
nothing in the copy. A new vat starts from the kernel as shipped, so slots
added to `traits` objects in one vat are not seen by another.

`spawn:` answers a **far reference** to the copy. Holding `traits vat` is
what lets code start vats. Methods cannot name `traits`, so code a model
wrote can start one only if it was handed the means.

### Sending

An ordinary message cannot be sent to a far reference; trying is an error
that says to use `<-`.

```
p := counter <- add: 3.
```

An eventual send puts the message on the receiver's vat's queue and answers
a **promise** at once. The receiver can be a far reference, an object of
the same vat, or a promise. Messages from one vat to another arrive in the
order they were sent.

A vat takes one thing from its queue at a time and runs it to the end. That
is a **turn**. While a turn runs, nothing else changes the vat's objects, so
code inside a vat needs no locks and never sees a half-finished change.

### What crosses

| Sent | Arrives as |
|---|---|
| integer, float, string, symbol, `nil`, `true`, `false` | the same value |
| array | a copy, elements treated the same way; shared and cyclic structure is kept |
| port | the same port |
| far reference | the same far reference, or the object itself when it returns to the vat it points into |
| any other object, a block, a promise | a far reference to it |

Arguments and answers both follow this table. An object with behaviour is
never copied by a message, only by `spawn:`. So an array is a way to send
data, and an object is a way to hand over something to talk to.

### Promises

```
(counter <- add: 4) whenResolved: [ :n | n printLine ].
(counter <- nope)   whenBroken:   [ :e | e message printLine ].
p whenResolved: [ :n | ... ] whenBroken: [ :e | ... ].
```

The block runs in a later turn of the vat that asked, once the answer is
known. `whenResolved:` and `whenBroken:` answer a new promise, for what the
block answers. An outcome nobody handles passes to that promise, so an error
travels down a chain until a `whenBroken:` takes it, and what that block
answers mends the chain from there.

A turn that ends in an error **breaks** the promise for its answer. The
error arrives as an error object (section 4) with the message, summary and
trace from the vat where it happened.

A message sent to a promise is sent on to the answer when there is one:
`(maker <- newCounter) <- add: 5` needs no block. If a method answers a
promise, whoever asked gets that promise's outcome, not a promise for a
promise.

Any value answers `whenResolved:`, so code need not know whether it holds a
promise. A promise prints as `a promise`, `a promise for 7` or
`a broken promise: ...`. There is no way to take the value out of a promise
except by reacting to it, and no way for Skep code to settle one.

An eventual send whose promise is thrown away makes no promise and gets no
reply. In a method that is every send without `^` in front of it, or
without something else taking its value: `far <- note: x.` is a tell, and
`^ far <- note: x` answers the promise. Which of the two a method means
also decides where an error goes: to whoever holds the promise, or, for a
tell, to the supervisor.

### A vat as an object

A far reference lets its holder send messages to one object. The vat itself
is a different thing to hold: it lets its holder see what the whole vat is
doing, and stop or end it. Nobody gets it by being sent a far reference.

```
v := traits vat start: proto.       the vat; spawn: answers v root instead
v root                              a far reference to its first object
traits vat current                  the vat this code is running in
environment vats                   every vat in the environment that has not ended
v traits                            a far reference to the object `traits` there
```

| Message | Answers |
|---|---|
| `id` | its number in the environment |
| `state` | `#running` (the one asking), `#waiting` (for a port), `#stopped`, `#busy` (it has work), `#idle`, `#ended` |
| `doing` | the selector of the message it is in the middle of, or `nil` |
| `waitingOn` | the name of the port it asked, or `nil` |
| `queue`, `queued` | the selectors of the messages waiting for it, in order, and how many |
| `turns` | how many turns it has run |
| `heapUsed`, `heapSize` | bytes |
| `collections` | how often its memory has been collected |
| `exports`, `pending` | how many of its objects other vats can refer to; how many of its promises wait on another vat |
| `supervisor` | who is told of its errors |
| `started` | the vats it started or had copied that have not ended |

So while an agent waits for a model, another vat can see that it is
`#waiting` on `#model` in the middle of `#greet:`. A vat sees selectors,
never arguments. A vat object sent to another vat is the same vat there,
and two are `=` when they stand for the same vat.

`stop` makes a vat start no new turn; messages for it wait in its queue,
and a turn it is in the middle of is finished. `resume` undoes that. `end`
gives back the vat's memory and drops whatever it was doing or had still to
do. Every promise that was waiting on it, and the promise for any message
sent to it afterwards, is broken with `the vat that was asked has ended`.
A vat that ends itself stops at that point: the rest of the turn does not
run. The main vat cannot be ended.

`v traits` leads to all that is built in there, a mirror among it, and so to
all the vat holds: whoever has a vat can look into it and change it. That is
not more than was so before, since who has a vat can end it, copy it and look
at the copy; and it is why nobody gets the vat with a far reference. For the
VM it is the reference with number 0, which every vat answers to without its
table of exports knowing of it: nothing to count, to save or to give up.

`environment`, which the host hands the top level, is the whole of it: whoever
holds it holds every vat. What makes it so is the port it has, which
`_EnvironmentVats` asks for; `traits environment` alone answers none.

### The wall between vats

Decided and built 1 January 2027. Tests: `tests/outside_reach.skep`,
`walls.skep`, `vats_list.skep` and `package_apart.skep`.

**What was wrong.** A message from another vat was looked up as one from within.
In Skep a slot is a message, so a far reference to an agent was enough to read
and set its slots, to walk by them to a mirror (`tasks coders runner mirrors`) and
to have that evaluate text in the agent's vat; a link made it so across machines.
From within, 47 of the 131 built-in objects led by their slots to a mirror, to
`traits` or to the vats, and `traits environment vats` answered every vat to who
had `traits`.

**What others do.** Smalltalk and Self have no wall. Squeak's Islands found out
how many holes a live system has when one is added later (globals, `instVarAt:`,
a primitive that goes through every object). Self had private slots that an object could
read if it shared the parent they were in, so whoever made a child could read
them, and gave them up. Newspeak has no global names, mirrors that are handed out,
and members that are public only if they say so. E gives a module nothing it
was not passed, and what modules share is frozen. Hardened JavaScript freezes what
is built in and gives each compartment globals of its own. Skep had the
second half of each (a shared kernel nobody can write to, limits on memory and
fuel, ports that are handed over) and not the first.

**The vat is the unit of trust.** Within one, everything is as open as in
Smalltalk: any object that has another can send it anything. The walls are
around it. So nothing here protects an object from code of its own vat, and what is
not trusted gets a vat of its own.

#### 1. What a message from another vat may name

| From another vat | `name` | `_name` |
|---|---|---|
| a method | is run | is refused |
| a slot that is no method, read or set | is refused | is refused |

- **A method whose name begins with `_` is private** to its vat. This says
  nothing about whether it is described with `?`: a description is for who reads,
  and being private is for who calls.
- **A slot is never read or set from outside**, whatever its name. Slots are
  where an object keeps what it was handed, and a reference to one of those can be
  used. One forgotten sign would give it away without a sound, while a slot that
  ought to be readable is an error that says so, and one line:

      bank := (|
          _gold := 100.
          gold = ( ^ _gold ).
      |).

  The price is that `done := false` and `done = ( ... )` are not the same to who
  asks from outside, as they are from within. On a slot `_` protects nothing
  more; it leaves the name free for a method.
- **A method that is built in is closed unless it is opened.** An agent inherits
  `rewrite:because:`, which is for its own vat: from outside it let anybody have
  the model write a method anew. To name it `_rewrite:because:` would be wrong,
  since programs are meant to call it. So every method of the kernel and the
  libraries is closed, and each object opens those that are for others, in its
  source: `traits agent _Open: #( ask: task: )`. What `traits object` has for every
  value is open where it only asks (`printString`, `offers`, `=`, `isNil`) and closed
  where it changes or shows (`addSlots:`, `slotNames`, `clone`, `halt`).
- `perform:with:` from outside is the message it carries, and is judged as that.
- A message nobody has a slot for goes its usual way, to `notUnderstood:with:`.
  An open agent is meant to be asked what it does not know yet.
- What is refused is an error of the kind `#refused`, whose text says why. The turn that
  refuses is never kept as a halted one (`vat_keeps_turn`): nothing in the vat went
  wrong, and a sender could fill its debugger from outside.

**What is from outside.** A message that came out of a mailbox, which is every
one another vat sent, and every one that came over a link. `self <- _step` and a
send to any other object of the vat is the vat's own. A message sent to a promise
of this vat, and waiting there for what the promise comes to, is still from
outside when it gets on: where it came from is kept with it. What the VM itself
sends (to a supervisor, `failed:in:`) is not judged.

**Who has the vat** has everything in it, as before. `aVat traits` is the
reference with number 0, which only the vat answers and which no object can hand
out, and a message to that is taken as from within. So `aVat traits <- mirror`
goes on working, and the mirror it leads to has all its methods open: whoever has
a reference to a mirror was given it.

**In the VM** this is one question as a turn begins, and only for a message from
outside: is there a method for it, is that open, and does its name begin with
`_`? If so the turn starts as it always did. If not it starts in
`traits vat arrived:to:with:`, which is Skep, and decides: what it refuses and
what it says are no business of the VM's. (All of it in Skep was tried. It made a
message between vats two thirds dearer. In C, and with the place of a receiver's
own method kept where that of its assignments is, `ring`, `asks`, `chatter` and
`fanout` take as long as before.) A method has one flag more, closed,
which the loader sets for what is built in and `_Open:` takes away.

**`offers` says the same.** It lists what may be asked from outside and nothing
else: no slots, no names with `_`, nothing that is closed. What was data about an
object is now also what its holder can count on.

**In the language**, `_` and a capital is a primitive (`_SlotAt:`; all of them are
written so) and `_` and anything else is a name like any other. Code compiled
at run time can write the second and not the first, as before.

#### 2. No way by slots to what has power

The library's objects need mirrors, the compiler and the vats, and held them in
slots, from where anything could take them. They are to name them in their code
instead: `_Traits` is a primitive that answers the vat's `traits`, so a method
of a library says `_Traits mirror on: x`, and there is nothing to walk to. Only the
kernel and the libraries can name a primitive. The rule that a primitive is named
in one method is broken for this one on purpose, since a method that answered it
would be the way again.

`tests/walls.skep` walks from every built-in object by its slots, and fails if one
that is not itself a power (a list in the test) leads to a mirror, to
`traits`, to a vat, the environment, the compiler or an evaluator. Before, 47 of
131 did; none does.

This is less than a wall. It is what makes "an agent's method can use what it was
handed" true of a method a model wrote, in the vat where it runs; methods that
answer something with power are not found by walking and have to be read.

#### 3. Every vat, for who holds the environment

`vats` is a message to the environment the host handed over (`environment`), which
has its port: the primitive asks for the port and refuses anything else, and a port
cannot be made by a program. `traits environment vats` is an error.

What is left without it: `traits vat` starts vats, and who starts one has it;
`traits vat current` is one's own; a supervisor is told which vat an error was in, and
is given that vat.

#### 4. What is not trusted, in a vat of its own

    stock := packages start: 'stock' granting: #( clock ).
    (stock shelf <- sell: 3) whenResolved: [ :left | left printLine ].

As `load:granting:`, and the package runs in a vat that is started for it, with
what it needs, its own copies of them. What it offers arrives as far references.
It has what it asked for and was given, and a smaller `traits`: the built-in
objects but for those that have power (`withheld` in `lib/package.skep`). Without a
mirror, `traits vat` or the compiler it cannot look
around in its vat or lift the limits the vat was given. Its vat may
change built-in objects, since the copies are its own. What is copied into the
vat is the text of each package and what was granted, and nothing that leads back
to who started it.

An agent's crew and a model's code start vats, so a package can have them
started. A vat begins with the limits of the one that started it, and a vat that
has a limit gives no other vat more than that. How many it starts is not
limited. Each vat knows which one started or copied it, so what a package started
ends with it (`aVat started`, `endAll`).

`(packages at: 'stock') vat` is the vat, to limit or end; `packages remove:` ends it.
What is running there cannot be compared with its text from here, so `changes`,
`save` and `reload` are for packages that were loaded.

#### What this does not do

- One vat's code is not protected from itself, as said.
- A method that is open can still be wrong: one that answers an inner object
  hands it over.
- How long something takes can be measured, and how much memory is left. Nothing
  is done about what can be learned so.
- Whoever can type at the prompt, reaches the editor or is served has the
  environment. That is a door for its owner, and not one for guests.
- The kernel and the libraries are trusted, and are some 17,700 lines that nobody
  from outside has read for this.

### What an object offers

`anObject offers` answers what the object can be asked, as data: an
array with, for each of its methods or of a parent's that another vat may call,
`{ selector. how it is called. intent or nil. #method or #unwritten }`.
How it is called is the selector written out with the names of its
arguments (`'sell: n'`). Because it is strings, symbols and arrays it crosses
between vats as a copy (the table under "What crosses"), so
`aFarReference <- offers` asks an object of another vat, and the answer can be
kept, printed or put in a request to a model. `offers` sent to a far reference
itself answers that promise.

It is a method of `traits object`, written in Skep over the primitives
a mirror uses, and so an object may define its own, as E lets an object answer
for itself (`__getAllegedType`): the answer is what the object alleges. The one
it inherits lists exactly what is open. Leaving something out of one's own
is no protection, and is not meant as one: that is what `_` is for. What `offers`
is for is the opposite of guessing: two agents written apart, one holding a
reference to the other, and no shared names.

Left out, by the method of `traits object`: slots that hold something, private
and closed methods, the source of methods; what every value understands; a name
hidden by a nearer slot. Parents are followed nearest first, eight deep, each
once however it is reached.

(Before the wall it listed slots too, `stock` and `stock: value` among them, and
a model that was shown it was being told how to set them.)

An environment that holds a far reference into another environment asks the
same message the same way (Links between environments).

**Used by the synthesiser.** `aSynthesiser learn: aFarReference` asks
the object and keeps what it said; a request then shows it under each
slot of the receiver that holds that object (`source offers:` and the
entries as they are called, with intents), after `receiver:` and
`inherits:`. It is asked once and shown as it was: a turn cannot wait
for another vat, so the synthesiser cannot ask while it writes. The
driver's primer says what `<far>` is, that such an object is sent to
with `<-`, and what a promise is.

### What vats share

One copy of the built-in objects, taken when the kernel has loaded,
belongs to the environment. Every vat points straight into that copy and
starts with nothing of the kernel in its own memory but a lobby. That
includes the first vat, though it may change the built-in objects, so
that at the prompt `traits integer addSlot: ...` goes on working: such a
vat takes its own copy when it first changes one (below).

- Nothing changes the copy. A write to an object in it is an error in the
  vat that tried, unless that vat may have its own (below): assigning a
  slot, adding or removing one, storing into an array, changing a
  method's notes. The check is made where a write is
  looked up, before it can be cached, so sends that hit their cache do
  not pay for it.
- The collector does not copy it and does not look inside it. Nothing in
  it points into any vat.
- A shared method cannot hold the inline caches of every vat that runs
  it. Each has a number, and a vat keeps its caches for shared methods in
  a table of its own. A context holds the caches its sends use, whichever
  kind they are, so a send does not ask.
- The host is asked to make the copy read-only (`SkepHost.seal`), and the
  command-line host does. A write the VM failed to refuse then stops the
  program at that instruction instead of reaching another vat.

`traits vat startOwning: anObject` starts a vat that may change the
built-in objects, as the first vat may. Decided (December 2026): such a
vat shares them like any other until it first changes one. That change
is not refused. The vat takes its own copy of all of them and the
instruction that wanted the change is run again, to find the vat's own
object this time; the program sees only that the change was made.
`aVat isOwning` says whether a vat may; `aVat isSharing` whether it is
still without a copy.

Taking the copy is a collection in which what is shared is copied like
anything else (`vat_take_copy`). Every shared object the vat can reach
comes into its heap and every reference to one follows. Nothing may be
written into a shared object, so where each has gone is kept beside,
in a table that lasts as long as the collection. Running the instruction
again is what the debugger's `retry` does, and uses the same record of
what failed: a refused change gives up before it has changed anything,
at each of the seven places a change is refused.

Before this the first vat had its copy from its start, and its collector
copied it at every collection, 216 KB of objects that almost no program
changes. A program that changes none now never pays for them: the first
vat starts with 6 KB in use, an empty top level saves as 21 KB where it
was 136 (14 since symbols are shared, below), and starting takes 0.13 ms
less. A vat that has taken its copy
is where every owning vat was before: it has their memory and copies
them at each collection. A part of the heap that stays put would end
that too, and is not built.

Measured on the benchmarks, none of which changes a built-in object, as
machine instructions executed, which do not vary from run to run:

              instructions, millions       against the commit
              before     now               before
    fib       3229       3049              -5.6 %
    sends     2880       2769              -3.9 %
    blocks    1394       1343              -3.7 %
    objects   1613       1569              -2.8 %

In CPU time the gain is larger where there is one, since copying is
bound by memory: fib 0.195 s to 0.176, sends 0.158 to 0.137. The suite
gained most, because its second mode collects at every allocation: 127 s
to 39.

This is the first form of `freeze`, and coarser than the one planned. A
vat owns all of the kernel or none of it. Owning one object of it, with
the rest shared, needs every reference to a trait to go through a table
the vat can change, which is what named, versioned lineages will bring
(M4). And only the kernel is shared so far: there is not yet a `freeze`
that Skep code applies to objects of its own.

**Threads.** Decided: with more than one thread, which vat's turn runs
next will not be the same from run to run. Each vat still runs its own
turns in order and one at a time, and a run on one thread stays exactly
repeatable. Replaying a threaded run needs one more kind of entry in the
journal: which vat ran next.

**Symbols are shared like the rest.** A vat that shares the kernel looks a
symbol up in the kernel's table first, which nothing changes, and then in a
small one of its own, for the symbols it has made (`sym_intern`). Until
January 2027 each vat had a copy of the whole table. That was not seen to
cost anything until two libraries more made the table twice as large: 64 KB
for every vat, gone through at each of its collections and written with every
environment and for every attempt. Without it a vat starts in 10 microseconds
and not in 22, an attempt and its undo take 38 and not 178, and an environment
of 400 small vats is 0.76 MB and not 13.7. A vat that takes its copy of the
kernel takes the symbols too.

What is left that grows with the libraries is the table of a vat's caches for
shared methods: a word for each method there is, in each vat that has run one.

### The boot image

The copy of the built-in objects that vats share can be written out and
read back (`skep_boot_image`, `SkepConfig.boot`). It is a header, the
objects, and the symbol table. The pointers in it say where the objects
believed they were; reading it moves them to where they are, in one pass
over the objects, which is the pass that settles a fresh copy. A written
image always says it lies at the same address, so the same kernel gives
the same bytes from any build.

The command-line program is built twice. The first build has no boot image and
makes the built-in objects of a kernel that was compiled before; it is run
by the Makefile to compile the kernel as it is now and to write the boot image
(The build, below). The second build has that image inside it and starts
from it: its first vat shares it, like every vat. Starting and leaving
takes 1.9 ms, of which 1.3 is the process.

An image is loaded only by the VM that wrote it. It carries a stamp made
from the kernel's text, the table of primitives (compiled code names a
primitive by its place in it), and the numbers that lay out objects and
code. An image with another stamp is ignored, and a program that was given
no compiled kernel beside it (`--kernel`) does not start and says so.
`--stats` says which of the two it started from.

This was the first piece of M3. It saves what no vat has changed.

### Saving a running environment

`skep_env_save` turns the whole environment into bytes, an image, and
`skep_env_restore` puts them back (`src/snap.c`). Everything is in them:
every vat with its objects, the messages it has not read, its promises, the
turns a debugger keeps, its limits and its supervisor, and what it has done
to its own copy of the built-in objects.

It is short because of invariant 4. Between two calls of `skep_env_run`
no turn has anything on the C stack, so a vat is its memory and a record,
and saving is writing both as they stand. Loading reads them and moves
each pointer to where the memory now lies, in one pass over the objects, as
for the boot image. A pointer leads into the vat's own memory or into the
objects all vats share. One that leads anywhere else stops the save or the
load: invariant 9 is checked here for every pointer there is.

**The record** is what a vat is besides its objects, and so it is the list
of places where invariant 4 is kept only by care: the roots (the current
context, the queue, the tables of exports, promises waited for, the halted
turns, the symbols); whether the vat waits, for which port, has stopped or
ended; the turn under way and who is told how it ends; the two limits and
how much of each is used; the supervisor; the stepping state; the counts of
turns, sends and bytes. A field added to `Vat` that is not written here is
lost on saving, which is why `CLAUDE.md` says where it goes. Left out on
purpose: the root stack and what one error passes to the code that keeps
its turn, which are empty between runs, and the counts of collections and
of slices, which say what a process did and not what the environment is.

**When.** Between calls of `skep_env_run`, never inside one. A turn that
waits for a port, that the debugger keeps, or that a limit stopped is saved
as it stands and goes on in the loaded environment. The command-line host saves
when a vat asks through the environment port, at which point every other vat
has run until it has nothing to do or waits itself, and when the program is
done. Saving after `skep_env_run` has stopped for fuel in the middle of
a turn follows from the same reasoning and has no test, since this host
never does it.

**One state, one file.** Each vat is collected before it is written, which
lays its objects out in an order that depends only on what refers to what.
In the file a vat's own memory always claims to lie at one address and the
shared objects at another. So the bytes depend on the state of the environment
and not on where the process had its memory. The tests run a program
twice and compare the files, and load an image and save it at once and
compare again. Replay from a journal (below) is checked the same way: two
runs came to the same place if they save the same file.

When the collector ran is part of the state in one respect. A vat learns
that another has let go of a reference when that other vat collects, so
which exports are still held, and which place a new one takes, depend on
it. The same program run with `--gc-stress` and without saves different
files in 6 of the suite's 52 programs, all of which pass references
between vats. For the files to agree the collector has to run at the same
moments, and it does: a vat is given the size that follows from what is
alive in it when it is saved and when it is loaded (`vat_settle`), and
from there the same allocations fill the same space.

**The shared objects are not in the file.** They come from the program
that loads it, which must hold the same ones: the file carries the boot
image's stamp joined with a sum over the boot image's bytes, and
`skep_env_restore` refuses any other. A program that compiled its
kernel and one that started from the boot image hold the same objects,
and each loads what the other saved. A rebuilt program with a changed
kernel does not: this is the price of keeping one copy of the built-in
objects for every vat, and of keeping method source out of the heap. A
vat that has changed a built-in object has its own copy of them all in
its memory, so it is in the file, 211 KB of it; an empty top level saves
as 21 KB, and each vat adds what it made itself. Whether a vat may take
a copy is in its record.

**Ports** are objects in the environment and keep their numbers. The host finds
them again by the name the top level holds them under (`skep_port_find`).
A vat that was waiting for a port is still waiting, and the host answers
the request again: a method that a model was writing when the environment was
saved is asked for again from whatever answers `model` now. The first
request may have reached the outside before the save, so a port that
changes something is asked twice. A vat that had been given an error for
an answer and had not yet run keeps the error with its words.

**Who may save.** Saving is reached only through the environment port, like
every reach outside (invariant 6). The top level is handed `environment`.
Another vat can save only if it is handed the port, or a reference to
`environment`, which it then asks with `<-` so that the first vat does the
saving. `environment save: 'file'` answers `false` in the program that saved,
which goes on, and `true` in a program started from the file, at the same send.
The host does this with the number `skep_env_save` takes and
`skep_env_restore` gives back: it names the vat that asked, and after a
load the host answers that vat `resumed` where it answered `saved` before.
Policy, such as when to save and what to do on resuming, is Skep code.

**Not in the file**: anything of the host's. What was still to be read of
a file of source, the prompt's history, the connection to a driver, and how
far a recording had been played. A loaded environment finishes what was under
way and then reads the file or the prompt it is given.

**Trust.** A saved image is trusted as a program is. Loading checks the
shape of the file: lengths, that objects fill a vat's memory exactly, that
every pointer leads into that vat or the shared objects. It does not check
that the objects make sense, and a file changed by hand can stop the VM.

### The journal

An environment changes for two reasons: its own code runs, and something comes
in from outside. The first follows from the environment (invariant 5). So the
journal holds only the second, which is what the host does to the environment:

| Entry | Written by |
|---|---|
| `send` | `skep_send`: a message of the host's to `traits host` and the texts that went with it, which start things; a program's text comes in once, as the `reply` to the reader's `text` |
| `reply`, `error` | `skep_reply`, `skep_reply_error`: the answer, the port, and a number for the request it answers |
| `port` | `skep_port_add` |
| `check` | `skep_journal_begin` and `skep_env_save`: a number for the whole state |

The core writes them (`src/journal.c`), since the core is where they come
in, and hands each to the host's `journal` function as bytes; it reads and
writes no file. An answer is handed over before the vat can act on it.

**Where an entry falls** is told by fuel. Fuel is spent at the same places
however a run is cut into slices, so each entry says how much the environment
used since the entry before and how the last call of `skep_env_run`
ended. Replay runs the environment with exactly that much and is then at
exactly that place, in the middle of a turn if that is where the host was. This
asks nothing of the interpreter: `skep_env_run` counts what it used, and
that is the whole change to the scheduler. A host that answers ports late,
while other vats run, is replayed as exactly as one that answers at once.

**Checks.** A `check` holds the number of the file `skep_env_save` would
write, where one state is one file. Replay takes the same number at the
same place and stops if they differ, saying at which entry. Taking it
collects and settles every vat, which is why replay must do it too, and
why a check is also what makes the collector run at the same moments
afterwards. A check carries the collector's settings; a journal replayed
under others is refused at the start, with that reason.

**Replay** (`skep_journal_replay`) starts at the last check whose number
is that of the environment as it stands. So the same journal goes into a new
environment from its first entry, and into an image saved part of the way from
the check that save wrote. In the second case the vat that asked for the
save is answered `saved`, as the journal says, and not `resumed`: the
environment goes the way the first run went. What the environment writes while
it is replayed is written again. What the host itself printed is not, such as
the value of each statement at the prompt.

**What it gives.**

- *Nothing given is lost.* `--journal FILE` hands each entry to the
  operating system as it is made. If the program stops without warning,
  the same command applies the journal and goes on. What is lost is the
  running since the last entry, which is done again, and an answer that
  had not arrived, which is asked for again.
- *Any run again.* `--rerun FILE` puts a journal into an environment with no
  model, clock or recording present. `--until N` stops after entry N,
  with the environment as it was then and the prompt on it. With `-e ""`
  nothing is run after it, not even what was waiting when the run ended: that
  would ask this machine now, for a socket that is long gone, and be another
  environment than the run left (seen in one run of fifteen of a program that
  ends while a vat still reads from a socket). `--show-journal`
  lists what an environment was given: every statement and every answer of a
  model, in order.
- *A test of the VM.* The suite runs each of its programs with a journal,
  puts the journal into a new environment under another slicing, and compares
  the saved files. Anything that lets two runs differ shows there: an
  address used as a value, a count kept in C, state that the saved image
  leaves out. Building it turned up one case of the last: the words of an
  error that a port was answered with and that had not been raised yet.

**What it does not do.** The journal grows without end; dropping the
entries before a saved image is not built. Entries reach the operating
system, not necessarily the disk. The host's own state is not in it: a
file of source that was half read is not read on, though what was read is
there. Skep code cannot see the journal. And the files agree only under
the same collector settings, as above; under others the environment still gives
the same answers, which nothing checks yet.

**Per vat, and threads.** Every entry names the vat it went into, so a
vat's journal is the entries with its number. Messages between vats of
the environment are not entries, because with one thread their order follows.
With several threads it will not (decided above), and one more entry, the
order of turns, restores it. A message from another environment is
what a socket answered, and so an entry like any answer of a port.

**Cost.** Starting and leaving takes 1.3 ms; starting from a saved image of
136 KB, 2.1 ms; from one of 918 KB with 20 000 objects, 2.5 ms. Loading
first makes a new main vat and then replaces it, which is most of the
difference and can go.

### Giving up exports

An object that another vat refers to is held in its vat's export table,
which keeps it alive. It is given up when no reference to it is left
anywhere, by counting:

- The vat that owns an object counts one more reference each time it
  writes one into a message.
- A vat holds one far-reference object for each thing it refers to,
  however often it was handed the reference, and that object counts the
  times (`FAR_WEIGHT`). The table that finds it does not keep it alive.
  When a collection finds it dead, the owner is told that so many
  references are gone.
- A vat that passes a reference on to a third tells the owner "one more"
  as it does so, which is before the third can possibly let go.
- A reference that comes home is the object itself, and counts as one
  given up.
- A vat that ends gives up everything it referred to.

The owner gives the export up when its count reaches nothing, and the
place in the table is used again.

What vats tell an owner goes in a list of its own beside the mailbox, kept
in order. The owner reads it each time it has read its mailbox, and not
before, so a message sent to an export just before its last reference
went has already been turned into a turn that holds the object. The list
wakes nobody: when a collector happens to run must not change which turn
comes next (invariant 5). It can change how soon `aVat exports` falls,
as it can change `heapUsed`.

Exports that C code refers to by number are never given up: a vat's first
object and a supervisor. `aVat collectGarbage` collects a vat now.

Not covered: two vats that refer to each other's objects in a ring keep
each other's exports for ever. Counting cannot see that; it needs the
collectors to cooperate, and is left for later.

### Limits

A vat can be limited in two ways, both set and read through the vat object
(`turnLimit:`, `memoryLimit:`, nil for none).

**Fuel for a turn.** The scheduler gives a turn no more fuel than its
limit leaves it, so the turn stops at exactly the safepoint where the
limit is reached, however the run is sliced. It stops as an error that
no `onError:` takes. If the vat keeps failed turns it is kept, and going
on from it starts a fresh allowance; otherwise the turn fails in the
usual way and the vat takes its next message.

**Memory.** A vat is measured when a turn ends, by a collection, once it
has allocated an eighth of its limit since it was last measured. If what
is alive is more than the limit, the vat is stopped, as `stop` stops it,
and its supervisor (or the host) is told as of an error. What happens then
is the supervisor's business: end it, or raise the limit and `resume` it.

A turn may go over the limit while it runs, up to twice as much, so that
one that ends a little over it has done its work and can be given more.
Past twice the limit the turn is stopped where it is, and no `onError:`
takes that; what it held goes with it, and the vat goes on unless it then
still holds too much. For this the interpreter compares what the vat has
allocated with a mark after each send and at each turn of a loop, and
when an eighth of the limit has been allocated since the last time it
collects and measures. That does not depend on when the collector happens
to run, or on how the run is sliced (invariant 5), since allocation is
counted the same however either goes. The mark is saved with an environment.
Before, only fuel stopped such a turn, and it does not stop one that
doubles a text: thirty rounds of that cost next to no fuel and took all
the memory the machine had, and the process with it. An array asked for
by its size is refused at once if it is more than the vat could hold.

### A vat forked

`aVat fork` answers a new vat that is a copy of `aVat` as it stands.
`aVat fork: x` says where the copy starts: `x` is an object or a block of
the vat that asks, when it copies itself, or a far reference into the vat
copied. With nothing said the copy starts from the copy of the vat's
root, which the main vat does not have.

The copy holds every object the vat held, each referring to the others
as it did: not what is reachable from one object, as `start:` copies,
but the vat's memory. So the copy of the main vat has the top level's
names with what they held, a block copied with its method has that
method's temporaries, and an object that was only ever reachable from
inside the vat is there.

What a vat is besides its objects is not copied. The copy has no turn,
an empty queue and an empty mailbox, and has run nothing. A turn that was
halted in the vat is over in the copy. The copy is not stopped, keeps
no failed turns and has no supervisor, until it is told to and given
one. A vat in the middle of a turn can be copied, and the turn is not
the copy's. Its limits are
those of the vat it came from, so a vat that is limited is not rid of
its limit by copying itself; whoever holds the copy may change them.

Toward other vats the copy stands for itself:

- A far reference it holds is its own, and is counted where it leads at
  the moment of the copy, so the object stays kept for the copy when
  the vat it came from ends.
- Nobody refers to anything in the copy but its root. What the vat had
  handed out is the vat's.
- What the vat owed, the copy does not owe. A promise whose outcome
  another vat waits for is the same promise in the copy with nobody
  waiting.
- What the vat was owed, the copy is not owed. A promise that waited
  for an answer from another vat waits for ever in the copy: the answer
  goes to the vat that asked. (Not broken, because breaking it would run
  whatever in the copy had asked to hear, for an error that happened to
  nobody.)

A port the vat could ask, the copy can ask. The copy has the authority
of the vat it was copied from and no more; that is all of it, though,
and a trial that is to be kept from the outside needs the ports it may
ask said (`ROADMAP.md`, the attempt).

**How.** `_VatFork:` is a primitive of the vat that asks, not a message
to the vat copied, whose memory it reads where it lies and does not
change: `src/snap.c` copies it and moves the pointers, as loading an
environment does with no file between. What nothing refers to is copied too,
since another vat is not the asker's to collect, and the copy is
collected at once, so how it is laid out depends on what it holds and
not on when the vat it came from last collected. A copy is therefore
the same in a rerun, and a saved image with a copy in it is the same
file. On several threads another vat is read while no thread runs it,
under the environment's lock, which is held until the copy is whole: the
other threads wait for as long as copying and collecting it takes. A
vat that copies itself holds no lock for it.

**Seen from Skep.** A copy is a vat and nothing more: `traits environment
vats` lists it, a vat object stands for it, its limits and state are
asked the usual way. Nothing records which vat it was copied from: the
VM keeps no such state, so there is none that only C sees. If it is
wanted it is a field of the vat's record and of a saved image
(`ROADMAP.md`, Reflection).

**Cost.** The vat's memory, once over, in time and in space; a vat that
shares the built-in objects shares them still. No page is shared and
copied when written to: that would need the host, and is not what a
board with a few megabytes for a vat needs first.

### An attempt

`anObject attempt: aBlock ensuring: aCheck otherwise: aHandler` runs
`aBlock`, then `aCheck`. If the check answers `true` the attempt is kept
and answers what `aBlock` answered. If the check answers anything else,
or either block fails, the vat is put back as it was when the attempt
began and the attempt answers `aHandler value: reason`, the reason being
a string: the error's message, or `'what was to hold does not'`.
`attempt:asking:ensuring:otherwise:` names the ports the attempt may
ask. The receiver is whoever asks; nothing of it is used. It is the
in-place form of the trial that "Code that hardens" describes, and the
other form of "A vat forked": there the copy is somewhere else to try a
thing, here the copy is the way back.

**What is undone** is the vat's memory: every object, the names of the
top level, the symbols it has made, its table of exports and of
promises it waits on, the queue of turns, and, in a vat that may change
the built-in objects, whether it has taken its own copy of them. All of
that is in the vat's heap or its record (invariant 4), which is what
makes this one mechanism and not one for each kind of change.

**What is not undone**, because it is not the vat's to take back:

- What others have sent it. The mailbox belongs to the environment, and a vat
  reads it only when a turn starts, so nothing of it had reached the
  heap. It is read afterwards as always.
- The fuel it used, and the count of turns. A limit that could be got
  round by undoing would be no limit, and the scheduler's slices depend
  on fuel spent (invariant 5).
- What it printed.
- What a port did. So a port is refused inside an attempt unless every
  attempt that is open named it; what a named port did stays done.

**What does not leave.** A message a vat sends inside an attempt is
held in the vat and not put in any mailbox; so is each change to the
count of references to another vat's object that went with a message or
was dropped by the collector. Kept, with no attempt open any more, they
go out in the order they were made. Undone, they are let go: the vat
has the references it had, and nobody was told otherwise. A promise for
the answer to a held message is an ordinary pending promise and is
undone with the rest.

**What is refused**, since it changes something outside the vat's
memory at once: starting, copying, stopping, resuming, ending or
collecting a vat, changing a vat's limits, supervisor or whether its
failed turns are kept, `halt`, and going on from a halted turn. The
error names the act and is an ordinary error, so the attempt it happens
in is undone with that as the reason, unless the block catches it.

**A turn does not leave an attempt open.** The message is a method that
ends by keeping or undoing, and three things could get past it:

- A block that returns with `^` to a method further out. The
  interpreter refuses a return that passes the context an attempt began
  in.
- A failed turn being kept for the debugger, which would leave the vat
  inside an attempt for as long as someone looks at it, holding what it
  sent. A turn is not kept while an attempt is open, and a step does not
  stop inside one; the attempt is one step.
- A turn that ends for a reason no Skep code sees: it has used all the
  fuel a turn may use. The environment then puts the vat back to where the
  outermost attempt began, and the turn fails as it did. (A vat that is
  ended inside an attempt is gone, and what it held is let go.)

**How.** Three primitives, and the policy is the kernel method
(`kernel/object.skep`): when a check counts as failed, what the reason
is, that an error undoes.

- `_AttemptBegin: ports` leaves the vat waiting, as asking a port does.
  The environment answers it: the vat is collected, and its memory and the
  part of its record that says what it holds and where the turn stands
  are written as bytes that mean the same wherever they lie
  (`snap_checkpoint` in `src/snap.c`, the code that saves a vat to an
  environment). The bytes are kept in an object of the vat's own heap, in a
  list of the attempts that are open (`v->attempt`), each with the ports
  it named, the context it began in, and how many messages and counts
  were held when it began. Begin then answers nil.
- `_AttemptUndo: why` leaves the vat waiting again. The environment replaces
  the vat's memory by what the innermost attempt's bytes say
  (`snap_restore`), which puts the turn back where begin was waiting
  for its answer, lets go what has been held since, and answers begin a
  second time: with the reason. So the method reads as "begin answered
  something: it was undone".
- `_AttemptKeep` forgets the innermost attempt, and with none open hands
  on what was held.

Because the way back is an object in the heap, a vat inside an attempt
is collected, sliced by fuel, moved between threads and saved with an
environment like any other, and the inner attempt's way back is itself part
of what the outer one would restore. The held messages and counts are
the one part that is not in the heap (a message is bytes the environment
owns); they are in the vat's record in a saved image (`SNAP_FORMAT` 5),
and `tests/image/attempting` saves from inside two attempts.

**Determinism.** The collection at the start makes what is kept depend
on what the vat holds and not on when it last collected. Nothing of an
attempt enters the environment from outside, so the journal has no entry for
one: a rerun makes the same attempts and undoes the same ones. On
several threads a vat's attempt touches only that vat (invariant 10);
held messages are handed over when the attempt is kept, to the slice's
own list, and go out with the slice as all its messages do.

**Seen from Skep.** `aVat attempts` says how many attempts a vat is in.
That is all: the ports each named, where each began and what is held
are state only C sees (`ROADMAP.md`, Reflection).

**Cost.** One collection and one copy of the vat's memory to begin, the
copy kept in the vat until the attempt ends, and one more copy to undo.
Measured on a development machine: 30 microseconds for an attempt in
a vat that holds 15 KB, 75 at the prompt (80 KB), and 0.4 ms for a
megabyte that is one array; small objects cost up to twice that. A vat with a
memory limit is not stopped by the copy, since the limit is looked at
when a turn ends and the copy is gone by then; the space is taken from
the host all the same. Outside an attempt the cost is one comparison
where a message is posted and where a port is asked; the benchmarks
show no difference from the commit before.

**Left.** Only what the block names with `asking:` tells a port apart:
there is no port that says of itself that asking it changes nothing (a
clock), so reading the time inside an attempt needs the clock named.
What is undone is the whole vat, never part of it. An attempt cannot
span turns, so a trial that must wait for another vat's answer is a
fork.

### Promises made by hand

`traits resolver new` answers an object holding a new promise. The promise
remembers that object, and `resolve:` and `break:` settle it only when
their receiver is that same object, so neither holding the promise nor
inheriting from its resolver is a way to settle it. It is settled through
the vat's queue, as an answer from another vat is.

### Supervisors

An error can run out of people to tell. That happens in two ways: it ends a
turn nobody was waiting on (a message sent with its promise thrown away),
or it breaks a promise nobody has asked to hear about. The vat it happens
in then tells its **supervisor**:

```
boss := (| failed: anError in: aVat = ( ... ) |).
v := traits vat start: proto supervisor: boss.
v supervisor: other.
```

The supervisor is an object of the vat that named it, or a far reference.
It is sent `failed:in:` with the error and the vat, and what it does is up
to it: note it, `end` the vat, start another. A vat with no supervisor
tells the host, and so does a supervisor's vat when the error is in its
own `failed:in:`, so two vats supervising each other cannot pass an error
back and forth. The command-line host prints these as
`unhandled error in vat N: ...`.

A supervisor that answers `ended:` is also sent `ended: aVat` when a vat it
supervises ends, whoever ended it. One that does not answer it is not
asked.

The supervisor hears only of errors that have nowhere else to go. A send
that keeps its promise is a question, and an error in answering it
belongs to the asker: it breaks the promise, and the supervisor of the vat
that was asked is not told. A statement at the top level is such a send,
because its value is kept as the result, so `v root <- trip.` typed at the
prompt or on a line of a file is a question from the main vat. Inside a
method, with no `^` in front of it, the same send has no promise
and its errors go to the supervisor.

"Nobody has asked" is judged at the moment the promise breaks. A handler
attached later, in another turn, comes too late to stop the report, though
it still runs. At the prompt, a broken promise that is itself the result
of what was typed is not reported, since it is about to be printed.

### Halted turns: the debugger

In Smalltalk an error does not end the process it happens in. The process
stops where it is, and a debugger opens on it: its contexts can be read,
the method at fault corrected, and the process sent on its way. Skep has
the same, for a turn.

A vat **halts** when it has been told to: `aVat haltOnError: true`. The
prompt does that for the main vat; nothing else halts unless asked. In a
vat that halts, an error that no `onError:` takes does not end the turn.
The turn is kept as a **halted turn**: its contexts as they stood, the
error, and whoever is waiting for its outcome, who goes on waiting. The
error is still reported where it always was (the prompt prints it; the
host is told of one in any other turn), and the vat carries on with other
turns.

```
skep> shop add: 100
error: 'withTax' is not understood by the integer 100
  in add:
  in <top>
halted: `debug` is this turn. Look with `debug stack`; step with `debug step`; go on with `debug retry` or drop it with `debug terminate`.
skep[1]> debug stack
{add:. <top>}
skep[1]> debug context tempNamed: #price
100
skep[1]> traits integer addSlot: withTax = ( self + (self // 10) )
(| parent*. //. %. \\. asFloat. isEven. printString. to:do:. to:by:do:. timesRepeat:. isInteger. even. odd. asInteger. truncated. withTax |)
skep[1]> debug retry
110
```

`aVat halted` answers the vat's halted turns, oldest first, and at the top
level `debug` is the newest, or `nil`. The prompt shows how many there are.

| A halted turn answers | |
|---|---|
| `message`, `kind`, `trace`, `summary` | the error, as an error object gives it |
| `context` | the context the error happened in |
| `stack` | that context and its senders, newest first |
| `state` | `#halted`, `#resumed` (it went on) or `#ended` |
| `canRetry`, `canProceed` | whether those two ways of going on are open |

| A context answers | |
|---|---|
| `receiver`, `selector`, `isBlock`, `source` | what is running |
| `sender` | the context that called it, or `nil` |
| `names`, `arguments` | its variables' names, arguments first; the arguments' values |
| `tempNamed: #x`, `tempNamed: #x put: v` | read or change a variable |

There are four ways for a halted turn to go on, and one to give it up:

| | |
|---|---|
| `retry` | run the instruction that failed again. This is the one to use after writing a missing method or correcting an object. |
| `proceed: value` | go on as if the expression that failed had answered `value`. `proceed` is `proceed: nil`. |
| `restart: aContext` | send the message that made that context again, with its receiver and its arguments as they are now. The method is looked up afresh, so one written or changed since is the one that runs. `restart` restarts the newest. |
| `return: value from: aContext` | go on as if that context had answered `value`. |
| `terminate` | it will not go on. Everyone waiting for it gets the error that stopped it. |

`retry` repeats one instruction; `restart:` repeats a whole method from its
top, including whatever that method had already done. `retry` runs the
instruction with the receiver and arguments it had, so a variable changed
with `tempNamed:put:` takes effect through `restart:`.

Going on does not start anything new. The turn that asks is over at that
point, and its contexts are replaced by the halted turn's: it continues as
the halted turn. When it ends, its outcome goes to whoever was waiting for
the turn that asked and to whoever has been waiting for the halted one. So
`debug retry` at the prompt prints what the halted statement would have
printed, and a promise held in another vat for a message that halted is
resolved as if nothing had happened. If the turn fails again it is kept
again, still owing the same.

`self halt` stops a turn on purpose. No `onError:` takes it, and
`proceed` carries on after it. In a vat that does not halt it ends the
turn with the error `halt`.

**Waiting.** `aVat pause` keeps the turn that sends it in the same way,
for the opposite reason: nothing is wrong, and the turn waits for
something a later turn will bring. That turn takes it up with `proceed:
value`, and `pause` answers the value. Nobody is told of it (the host is
told of a halt), and the vat need not be one that halts. It is a third
reason to keep a turn and nothing else new in the VM: what waits, for
what, and what goes on with it is Skep code (`lib/code.skep`;
`tests/pause.skep` has it in twenty lines). A turn the host started
cannot pause, and neither can one in an attempt.

There is no `wait` for promises made of this, on purpose. While a turn
is paused the vat's other turns run and can change what it was in the
middle of, which is the one thing a turn is promised not to meet. Where
it is used, the vat was started for one piece of code and has no other
turns but those that bring its answers.

**Stepping.** A halted turn can go on and stop again shortly after.

| | |
|---|---|
| `step`, `stepInto` | run what is pending and stop at the next send or turn of a loop, wherever that is |
| `stepOver` | stop at the next one that is not inside something this context called |
| `stepOut` | stop at the next one in the context that called this one |
| `stepWithin: depth` | what the three above are made of: stop at the next one where the running context is no deeper than `depth` |
| `goOn` | go on from where it stands, with no stop asked for |
| `where`, `pending` | a line saying where it stands; the send it is about to make, as `{ selector. receiver. arguments }` |
| `reason` | `#error`, `#halt`, `#pause` or `#step` |

The VM's part in this is one mechanism and no policy. A turn that goes on
can be told a depth; the scheduler then runs it one unit of fuel at a
time, which is the slicing the interpreter already does, and keeps it
again at the first safepoint where the running context is no deeper than
that. Into, over and out are three choices of depth, and they are made in
the kernel. So is `pending`: a context shows where it stands as the VM
has it (`pc`, `depth`, and through primitives the code, literals and
stack at that point), the VM describes its instructions with `_Opcodes`,
and working out from those that the next instruction is a send, and of
what to whom, is Skep code.

What is shown when a turn is kept is the environment's to decide. The prompt
is Skep code (see "The prompt"), and its evaluator sends the top level
`haltedReport`, which the kernel defines there and anyone can define
again, and prints the string it answers.

A halted turn that is a statement which Skep code ran has that code's
contexts beneath the statement's. They are no part of what was entered,
so `stack` and `trace` end at the statement, as they do for a statement
the host ran; `wholeStack` has them all.

What is kept, and what is not:

- A turn the host started is kept only if the error happened beneath its
  first context. A statement that fails on the spot has nothing in it to
  look at, and can be given again.
- A vat keeps eight halted turns. With eight kept, a turn that fails ends
  as it would in a vat that does not halt.
- Halted turns are objects of their vat's heap. Another vat can count them
  (`aVat haltedCount`) but only code running in the vat can hold them, so
  a vat is debugged from outside through an object that lives in it.

Authority. A context shows the receiver of every activation in the turn,
so a halted turn reaches objects its holder was never given. It is handed
out only by the vat object, which already carries the right to see and
stop everything the vat does. An error object, which any `onError:` block
gets, carries text and no contexts.

### Order

The scheduler uses one thread and takes the vats in the order they were
started, round and round. A vat has its go: one turn, or a *slice* of
one. A turn that needs more than a slice of fuel (20,000 units, about a
fifth of a millisecond) is set down when it has used one, the other vats
have their go, and it is taken up where it stopped when its go comes
round. A vat that asks a port waits while the others go on.

A turn is still one vat's business from its start to its end: no other
turn of that vat runs in between, and no other vat can touch what it is
working on. What being set down changes is what the others can do
meanwhile, which is everything they could do anyway, and what a vat that
looks at another can see, which is now also a vat in the middle of a
turn.

Until December 2026 a turn ran to its end before another vat had a go.
That is simpler to say, and it meant that one vat working something out
for a second held every other vat for a second, the ones answering at
sockets among them. Erlang sets a process down after a count of
reductions for the same reason.

Where a turn is set down depends on the fuel the turn has used and on
nothing else: not on how the host slices its calls, not on when a
collector runs. So which vat runs next is the same in every run, and the
test suite checks that an environment with several vats executes the same
bytecodes, turns and messages in all three modes (`tests/slices.skep`
prints the order).

**When a port is answered.** The host answers; the environment says when it is
time (`SKEP_WAIT`). That is when the asking vat's go comes round again:
every other vat that could run has had one go since it asked, and no
more. Before, it was when nothing else could run at all, which with a
vat computing could be a long time. If the host has no answer yet (a
socket with nothing to read), it leaves the vat waiting and the others
go on; the environment names that vat to it again on every later return, so
that the host can look whether what it waits for has come, and says
`SKEP_WAIT` on its account only when nothing else can run. An answer the
host has at once therefore enters at a place that does not depend on how
the run is sliced. One that comes from outside in its own time enters
where the host happens to be, and the journal writes down where.

### Threads

Designed in December 2026 and built as designed, but for the journal's
part, which is last in the order of work at the end of this section and
not done. Where building it changed the design, this says so.

**What stays.** A vat runs one turn at a time, whatever runs it. Vats
share nothing they can change, so two of them can run at the same moment
without either seeing the other. With one thread nothing changes at all:
the scheduler above is kept as it is, and a run on one thread stays
exactly repeatable. Threads are asked for
(`SkepConfig.threads`, `--threads N`); the default is one.

**Where threads come from.** The core is C99 and has neither threads nor
locks (invariant 1), so the host lends them, through `SkepHost`:

- `lock` and `unlock`: one lock for the environment.
- `wait`, called with the lock held, gives it up, sleeps until `wake`,
  and takes it again; `wake` wakes every thread that waits.
- `helpers(work, arg)` has each other thread the host keeps run
  `work(arg)` beside the caller, and `rest` comes back when they all
  have. The command-line host keeps a pool of POSIX threads, made the
  first time they are called in.

The helpers are not called in until there has been more to do than one
thread does in a slice: a slice ran out of fuel while other vats were
ready. A program of a few short turns is run by the calling thread alone,
because a turn that is over in less time than it takes to hand a vat to
another thread is not worth handing over: with the helpers in from the
start, the ring benchmark ran nearly three times slower than on one
thread. A vat left in the middle of a turn, or with turns queued, by an
earlier call says the same at the start of the next, since a host gives
fuel a call at a time and the threads are not to be found out again in
each. The command-line host gives a call the fuel of one thread's call
for each thread, so that a call lasts as long.

**Which vat next.** The vats that may have something to do are kept in
two rings, in the order they came to (`ready` in the environment; a vat is put
in when a message reaches its mailbox, when it is let go with work left,
and when another vat resumes it or asks for its end). The first ring has
the vats whose last slice left them with nothing to do: vats that talk.
The second has those whose last slice ended for want of fuel: vats in a
long turn, or with a long queue of short ones. A thread takes every vat
in the first ring at once, up to sixteen, and they share one slice of
fuel; when that ring is empty it takes one vat from the second. So

- a vat that only answers messages is not kept waiting behind those
  that compute, however many of them there are (it would otherwise wait
  a slice for each of them at every message);
- the lock is taken once for sixteen short turns and not sixteen times;
- a vat with a long queue of short turns runs them one after another
  for a slice, and is not handed back after each;
- one time in eight a thread takes from the second ring first, so that
  vats that compute are not kept waiting for ever by vats that talk.

A vat in a batch whose slice another used up has not been run, and goes
back to be first. A vat is given its mailbox once in a slice, as the slice
begins. Of the vats a thread has taken together it runs one
at a time, so a vat may look at another of its own batch at once, and a
thread that waits to look at a vat elsewhere leaves its whole batch at
rest for others to look at.

What is not gained: many vats that only pass short messages to one
another run at the speed of one thread, a little under. Each hop needs
the lock, to put a message in another vat's mailbox, and one lock is all
there is.

A host gives all of these or none. Threads run only inside
`skep_env_run`: it comes back when no vat can go on, or the fuel is
spent, with every helper at rest. So everything else the host does with
an environment stays on one thread: answering ports, compiling a statement,
saving the environment, applying a journal. Saving needs no stopping of the
world, because outside `skep_env_run` the world is stopped.

**One lock, held briefly.** The lock guards what belongs to the environment
and not to a vat: the table of vats, each vat's mailbox, which thread
has which vat, how much fuel is left, the count of vats that have ended.
It is never held while Skep code runs. A thread takes it to choose a vat,
gives it up, runs that vat, and takes it again to put the vat back.

C99 has no atomic operations either, so there is no cheaper way to share
a word than under the lock. Finer locks (one for each mailbox) or
lock-free mailboxes would need C11 or the host again, and are worth it
only if the one lock is seen to be in the way. Where it will be felt is a
program of very short turns, like the ring benchmark, which passes one
message round and can only ever use one thread: it will be measured, and
is expected to lose something.

**Holding a vat.** A thread that runs a vat holds it, and only the
holder touches its memory. Holding is granted under the lock, for a slice
of fuel and not for a whole turn: a turn that outlasts its slice goes
back and is taken up again, by any thread, where it stopped. That is
possible because a vat between two instructions that can yield has
everything in its heap (invariant 4), which is what already lets a turn
be cut for fuel, saved, and stepped.

**Messages.** What a vat sends during a slice is kept by the vat and put
into the mailboxes of the others when the slice ends, under the lock, in
the order it was sent. A vat reads its mailbox when a slice of its own
begins. So everything a slice takes from outside is fixed when it
begins, and everything it gives is given when it ends. It costs a
message at most one slice of delay, and it is what makes a threaded run
something that can be written down: two lists of moments, slices
beginning and slices ending, in the order the lock saw them.

**Looking at another vat.** `aVat doing`, `queue`, `heapUsed`, `stop`,
`end`, `collect` and the rest read or change another vat's record where
it stands. With one thread that is sound, because the other vat is
between turns. With several, the asker waits until nobody holds the
other vat, which is at most one slice, and looks under the lock. While it
waits its own vat can be looked at in turn, being at rest inside a
primitive, so two vats that look at each other do not wait for ever.
A look may read the other vat's record and memory and change its record;
it may not change its memory, which is its holder's. So ending another
vat, and collecting it, are asked for and done by whichever thread takes
the vat up next, or when the threads come to rest, which is before
`skep_env_run` returns: by the host's next statement `isEnded` is
true. This departs from what this document said before, that such
messages would become requests answered with promises: waiting one slice
keeps them the plain messages they are, in every program written so far.

**What is given up.** With more than one thread, which vat goes next is
not the same from run to run (decided above), so what several vats print
comes in an order that varies, and `aVat doing` asked of a busy vat may
answer either way. Each vat by itself still does the same thing with the
same messages in the same order.

**The journal.** A journal places what enters the environment by the fuel
spent before it, which only means something on one thread. On several it
has entries for the order of the run as well: "A journal on several
threads", below.

**How it will be shown right.** A build under the thread sanitizer
(`make tsan`) that runs every program of the suite on four threads,
which finds a word touched by two threads without the lock whether or
not it went wrong that time. Programs whose answer does not depend on
order (a sum gathered from many vats) compared with their expected
output on four threads, many times over. The suite as it is, on one
thread, unchanged. And a benchmark of independent work in several vats,
for what threads are for.

**Measured**, on a machine with two cores, best of seven runs, by
`bench/threads.skep`, a Skep program that times every program of many
vats on one thread and on several (it runs them through `processes`):

                 one thread   --threads 2
    crowd        1.195 s      0.638 s    sixteen vats, a long turn each
    spread       0.138 s      0.077 s    eight, with less work
    fanout       0.218 s      0.107 s    eight, 40,000 short turns queued
    mixed        0.732 s      0.513 s    all three kinds at once
    chatter      0.052 s      0.064 s    eight pairs that only talk
    ring         0.139 s      0.157 s    one message going round
    asks         0.066 s      0.082 s    questions and answers

The machine's second core is not always there: on other runs `crowd`
came to 0.82 s. The first four use both cores. The last three can use
one thread only, or gain nothing from a second, and pay for the lock: a
tenth to a fifth more time. Without `--threads` nothing is paid: the
scheduler for one thread is the one that was there, and the suite runs
on it as before.

As first built, the helpers were called in only when a single turn
outlasted a slice, a thread took one vat at a time, and the host's call
of 100,000 units of fuel was shared by all the threads, so that with
eight threads a call was over almost as soon as they were awake:
`spread` took 0.099 s on two threads here and used two cores of ten on a
larger machine, `fanout` gained nothing (0.199 s), and `mixed` 0.619 s.

The thread sanitizer finds nothing in 187 runs of the six programs in
`tests/threads` (`make tsan`), and reports at once when the lock is taken
off the mailbox, which is how it is known to be looking.

**The order of work.**

1. Done. The host's six functions, and the pool in the command-line
   host.
2. Done. The threaded scheduler beside the present one: holding, slices,
   the lock around mailboxes and the table of vats.
3. Done. Messages kept until the slice ends; looking at another vat by
   waiting.
4. Done. `make tsan`, the order-free tests, the benchmark.
5. Done. A journal kept on several threads.

**A journal on several threads.** A vat by itself does what follows from
what it is given, on several threads as on one. What differs from run to
run is only the order in which vats touch what they share, and all of
that is under the one lock. So the order in which the lock is taken, at
the moments that matter, is the run. There are three:

- a thread **takes** vats: which, and how much fuel for all of them. Each
  is given what is in its mailbox then, taken out in one go, and nothing
  more until its next slice;
- a vat **looks**: in the middle of its slice it reads another vat's
  record, or which vats there are, or makes one (the order decides their
  numbers), or something is written or reported in its name;
- a thread **gives**: a slice is over, what its vats sent goes to the
  others, and one that has ended is gone.

They are noted as they happen, under the lock, in one to four bytes each
and a few more for a take, and when `skep_env_run` comes back what it
noted is an entry of the journal (`order`), before the host answers
anything. What enters from outside then needs no fuel to be placed by: it
came between two calls.

**A rerun runs on as many threads as the run did**, and each waits for its
turn at those moments and at no other. This is not what was planned. The
plan was a rerun on one thread that follows the list, and it would have
had to leave a vat in the middle of a primitive, at its look, and come
back to it later: a second way of running a vat, in the interpreter, for
reruns alone. With threads a vat that has to wait waits where it stands,
the code that runs it is the same line for line (`hand_take`, `hand_run`
and `hand_give` in `src/environment.c`), and the parts between two moments run
side by side as they did in the run. What it costs is that a host without
threads cannot rerun a journal that was kept on several. The command-line
host lends them for a rerun whatever `--threads` says.

It had been left open whether a look has to be written down as the value
it saw. It does not: at the same place in the order the other vat is in
the same state, so it sees the same.

**The test is that a rerun saves the same file**, byte for byte, and
prints the same, errors included. `tests/journal/race` is a program whose
vats race for what they print, look at each other's memory, state and
queues in the middle of turns, and start, copy, limit and end vats while
others do. It found what reading the code had not: a new vat noted how
many vats had ended at the moment its record was made and not when it was
given its number, so whether it was taken up once for nothing depended on
the order of two threads. After that 2,400 runs came to 1,602 different
outcomes and every rerun to its own.

A run that goes another way than the order says is noticed, since every
moment names its vat and a give says how much fuel was left; from there
nobody waits for a turn, the slices in hand are brought to an end, and the
rerun says that the environment and the journal part ways. An order nobody
could follow, because it takes a vat that is in another's hands or more
threads than there are, is refused the same way: of 1,563 journals with
bytes changed at random 1,561 were turned away, two did the same as
before, and none hung.

**What it costs**, on the machine with two cores, middle of nine runs,
with `--threads 2`:

                 no journal   a journal
    crowd        0.773 s      0.750 s
    spread       0.090 s      0.101 s
    fanout       0.120 s      0.128 s
    mixed        0.485 s      0.509 s
    chatter      0.072 s      0.077 s
    ring         0.155 s      0.180 s
    asks         0.077 s      0.101 s

The time is that of taking the state's number at the start, and of the
moments. Vats that compute have few; vats that only talk have hundreds
of thousands, and there the file grows as well: `ring` writes 2.8 MB in 0.18 s, `crowd`
38 kB in 0.7 s. A rerun takes about as long as the run (`crowd`: 0.71 to
0.81 s, against 1.2 s on one thread).

Taking the mailbox out in one go when a slice begins, and not a message
at a time under the lock when the vat first starts a turn, was needed for
this and is quicker without a journal too: `asks` 6%, `fanout` 7%,
`mixed` 12% on two threads.

What a slice knows of the others is now all from the moment it began:
also whether a vat has ended, which decides if an error goes to a
supervisor or to the host.

**What an unlocked read is.** Every place where the VM reads something of
the environment's in the middle of a slice is a place where a rerun can part
from the run, and the thread sanitizer finds only those that two threads
came to at once. A new one goes through `vat_turn` (`src/environment.c`), or
through what the slice was given when it began.

### The machine's commands

The host hands the top level a port, `processPort`, and an object that
asks it, `processes` (`lib/os.skep`). Asked `run COMMAND`, the port has
the machine's shell run the command, waits, and answers its exit status,
the microseconds it took, and what it wrote to its output. That is the
whole mechanism; splitting the output into lines, and everything a tool
makes of an outcome, is Skep code.

It is there so that the tools of this repository can be Skep programs
and not shell or Python: a tool mostly runs other programs. It is the
first of the ports of L2, and the least of what "processes" is to mean
there: a command is waited for, and one that writes without end is read
without end.

A command can also be started and spoken to (`start COMMAND`). The host
makes a pair of connected sockets, gives one end to the command as its
input and its output, and puts the other in the table it keeps for the
socket port, with a number: from there on it is a connection, and the
process port is asked `read`, `write`, `end` and `close` of it in the
socket port's words. So there is one way to wait for bytes from outside
and not two, a vat that waits for a command waits by itself, and `traits
program` is `traits connection` with one message more (`stop`). The
command is a process group of its own, so that telling it to end reaches
what its shell started. It is told twice: a shell holds signals back
while it starts a program, so what it was starting at that moment was not
there to be told, and is once the shell has ended. Its error output is
this program's.

A read may say how long it waits (`read N MOST MILLIS`), which is the
first time there is in Skep that something ends because time has passed.
That it did is an answer of the port's, and so it is in the journal, and
a rerun gives up where the run did without waiting. It decides one more
thing: a statement is over when every vat that is left waits for a
socket, but one that waits for no longer than so much is waited for, as
one that waits for a model is. Otherwise what an agent in another vat was
asked would be answered after the statement that asked was over. What it
waits for has to be looked for, though. A browser keeps its connection open
when it has nothing more to ask, and the web server gives such a one up
after some seconds; while that was waited for, no statement at the prompt
was over as long as a page was open. So the host counts a wait with an end
only if the socket is one a read or a write is held up on
(`deadline_counts` in `src/main.c`, `tests/idle.skep`). `quit` at the prompt
leaves without waiting for anything of the kind.

Asked `feed N`, with a command of N bytes and then any bytes at all on
the next line, the port runs the command with those bytes to read. A
second port, `consolePort` with the object `console`, answers the next
line of the program's own standard input, having first sent on what the
program printed. With the two a Skep program can stand in a pipe and
speak to another program, which is what a driver does.

For JSON and for anything else that works a string out a byte at a time
there is one new primitive, `_IntAsCharacter` (`65 asCharacter`): the
string of one character. Skep code could read what a string is made of
(`codeAt:`) but had no way to make a string that was not in its source. The
JSON reader and writer themselves are Skep code (`lib/json.skep`).

It is the widest authority a program can be given, and it is given the
way every other is (invariant 6): to the top level, by the host, as an
object that must be held. Code compiled at run time cannot name it. An
answer is in the journal like any port's, so a rerun runs nothing.

### Files, and what a program is told

**Files** are a port, `filePort`, and the object `files` that asks it
(`lib/os.skep`). The port reads a file whole and writes one whole (or
adds to its end), lists a directory's names in the order of their bytes,
says of a path whether it is a file, a directory or nothing, with a
file's size and when it was changed, and removes, renames and makes a
directory. A file as a stream, lines, and everything else is Skep code
on the string. Whole files, because that is what a tool wants and what
fits a port, which is asked once and answers once; a file too large to
hold, or one read as it grows, waits for requests that say where.

What goes wrong is said in a few fixed sentences, chosen by the host
from the machine's error and not the machine's own text for it, so that
what a program prints is the same on every machine. `files` adds the
path.

*Less than all files.* `files` is every file the person who started
Skep can reach. `files in: aPath` answers an object with the same
behaviour for one directory and what is under it: paths are taken from
there, and one that starts at the root or has `..` in it is refused.
This is the shape every authority here is to have, something that can be
cut down before it is handed on, and it is the first that can be. It is
a check of names, done in Skep: a link in the directory that leads out
of it is followed. Keeping to a directory whatever links it holds is for
the host to do, and is not done.

With a journal, what a file held when it was read is in the journal and
a rerun reads nothing; nor does it write. A write is something done and
not something learned, as running a command is, and a rerun is the environment
again, not the world again.

**What a program is told.** `skep FILE ARGS...`: the first thing on the
command line that is not an option is the file to run, and everything
after it is the program's, options and all. The console port answers
`arguments` with them and `program` with the file as it was written
there (`console arguments`, `console program`, and `console folder` for
the directory, which is how a tool finds what lies beside it). They are
answers of a port and not names put into the environment by the host, so
nothing new enters an environment that does not ask, and a journal has them
like any answer.

`environment exit: N` ends the program with status N, and `environment exit`
with
0. Leaving takes effect when the statement that asked has been run:
what is left of a file is not read. (It was read to its end before, and
only a prompt or a served environment took any notice.)

With these the repository's shell scripts are Skep programs, all of
them: the test runners (`tests/run_tests.skep`, `run_threads`,
`run_serve`, `run_live`), `bench/run.skep`, and the stand-ins for a
model and for an endpoint that the driver's tests use. Each prints what
the script it replaces printed. `tools/mcp.skep` is told its environment on
its command line.

What they needed besides files and arguments was little, and is in the
language now: a string looked for in another (`indexOf:`,
`includesSubstring:`) and replaced throughout (`copyReplaceAll:with:`),
in the kernel; what a command wrote as a shell would take it (`anOutcome
text`), and a word made whole for the shell (`processes quote:`).

The runners are run by the program they test, which is the point and
also the risk: a Skep that is broken badly enough cannot say so. The
runner and the tested program are separate arguments for that reason
(`build/skep tests/run_tests.skep other/skep`), and `make test` uses it:
the program with the kernel alone is tested by the whole one.

A program that is started and goes on while its starter does something
else is still the shell's doing: the test of a served environment starts the
server with `&` and looks at `ps` to know when it has ended. `processes`
waits for what it runs. One Python file is left, `tests/repl/keys.py`,
which types at the prompt through a pseudo-terminal; both want the same
thing, a started process as an object with something to read and write.

### Sockets

The host hands the top level a port, `socketPort`, and `lib/net.skep` the
objects that ask it: `sockets`, listeners and connections. The port
listens, connects, accepts, reads, writes and closes; a socket is a
number the host gives out. Lines, buffers and "read exactly this many"
are Skep code.

**Waiting.** A vat that asks a port waits, and the others run: that was
already so. What is new is that the host may leave a request unanswered.
`accept` and `read` on a socket with nothing there are not answered; the
host notes the socket, goes past that vat to the next that waits
(`skep_env_waiting_after`), and looks again when the socket has
something (`poll`). `connect` to another machine is the same: one that is
not there takes minutes to be found out, and only the vat that asked waits
for that (it was the whole program until there was a server to connect to
twenty times at once). So blocking is a vat's own business, as it is a
process's in Erlang or was a Process's in Smalltalk, and nothing in the
language had to change: there are no callbacks and no second kind of
read. The price is the one a turn always has: a vat in a loop that waits
hears no messages until the loop is over. A server gives the loop a vat
of its own.

**When a statement is over.** The host's loop ran until nothing in the
environment could go on. Now it runs until nothing can go on but vats that
wait for sockets, if the main vat is not one of them: the statement is
done and those vats are in the background. While the main vat itself
waits, the host waits with it. A program run from a file is kept going
after its last statement for as long as some vat waits; a served environment
watches its vats' sockets together with its askers; the prompt does not
watch them while it waits for a line, which is a gap.

**The journal.** What a socket answered is a port's reply and is written
down with the vat it was for, so a rerun gives each vat what it was
given, in the order it came, and opens nothing. Sockets are not in a
saved image and are not opened again when an environment goes on from its
journal: a number that was a socket is then an error to use. To take up
listening again is the program's to do (`door reopen`, for links).

**Authority.** The port can connect anywhere, and every listener and
connection holds the port in a slot, which whoever holds the object can
read. So handing out one connection hands out all of them. It is the
same for `processes` and the clock. What is wanted is an object that can
be used and not looked into, which is the facet that `freeze` is to
bring (see the roadmap); until then a connection is given only to code
that may have the port.

**What a wait means.** A statement is over when nothing can go on but
vats that wait for sockets, and a program when nothing waits. That is a
guess of the host's, and the code at the socket may know better, so it can
say (`wait N 0|1|2`): nobody waits for what may come here; the program
goes on for it; a statement is not over before it has come, or not before
so many milliseconds. A link (below) says the last while an answer is
owed.

**Writing.** What does not fit in what the machine holds for a socket is
written as the other end reads. The vat that asked waits, as one that
reads does, and the host goes on where it was. It used to stop the whole
environment, which with an environment at each end is a way for two machines to
wait for each other for ever. What two vats write to one socket is never
mixed.

Not built: reading the console's lines without a terminal and running a
command (`processes run:`) still stop the whole environment while they last;
there is no TLS, which C99 without
dependencies cannot have, so HTTPS stays with `curl`; and the host's
table of open sockets is not an object Skep code can look at.

A socket's number is never given twice, in one run or (as good as) in
another: an environment that goes on from its journal holds the numbers of
sockets that are gone, and a vat may hold the number of one that was
closed, and neither is to find itself reading somebody else's
connection.

The first thing built on this is the serving of an environment (below).

### Links between environments

An object of another environment, on this machine or another, is an ordinary
far reference, and everything said of far references holds: `<-`, promises,
what crosses (Vats, What crosses). It is a library, `lib/links.skep`, and
the VM knows nothing of it.

**How.** For each connection there is a vat, a *link*, at each end. For an
object of the other environment the link has a *stand-in*, an object of its own
that passes on whatever it is sent. What a program holds is a far
reference to the stand-in, which the VM treats as any other. So nothing
had to be added for a reference to be handed from vat to vat, to be `=` to
itself, to be let go of or to be saved, and the scheduler, the journal and
the wire between vats are as they were. The other way, a far reference
that names an environment as well as a vat, would have put connections, their
loss and the protocol into C.

A second vat at each end waits at the socket and hands over what comes,
whole, since a vat that waits hears nothing else.

What every object understands would be answered by the stand-in itself, so
it has a method for each such message that passes it on. They are made from
`traits object` when the program is built.

**What is said.** Each end first says `skep link 3` and ends the line;
another version is another first line. Then come frames, a count and so
many bytes. The first from each end is its half of the handshake (below),
and every later one is sealed. Inside each is one array:

| Frame | |
|---|---|
| `{ #open. q. secret }` | what is published under this? |
| `{ #send. q. n. selector. arguments }` | send this to your object n |
| `{ #answer. q. value }` | what came of question q |
| `{ #broken. q. kind. message. trace }` | or what went wrong |
| `{ #gone. n. times }` | I have let go of your n, which I was sent so many times |

Values are text in a grammar of their own (`lib/wire.skep`), the same for
any machine and any build. The format vats of one environment use
(`src/wire.c`) is neither: it has the machine's byte order and the
kernel's objects by their place, and trusts what it reads.

**What is read is doubted.** Every length, number and letter is looked at
before anything is made of it, a frame has a limit (4 KB until the other
has shown a good secret, 64 MB after), and names of things never given are
errors. A link with an end that does not speak as it should is over; that
is all that can come of it (`tests/links.skep`, `tests/wire.skep`).

**Rights.** An address is `skep://KEY@WHERE/SECRET`: the public key of the
door, a host and port or a path, and 128 bits from the machine's own source
(`randomPort`). Holding the secret is the right. The door looks it up in a
table and has the object; there is no name of one, and no list to be had.
References within a link are small numbers, and need not be hard to guess:
they are looked up in a table of what this end was given over this very
connection, so there is nothing to be had by guessing. What is published
can be withdrawn; what was handed out under it is not called back, which is
what a facet would be for.

**Encrypted**, always. The handshake is Noise's NK, as
`Noise_NK_25519_ChaChaPoly_BLAKE2b` (noiseprotocol.org): who comes knows the
door's public key from the address, both make a pair of keys for this
connection alone, and each says one thing of 48 bytes. Then who came knows
that it speaks to the door, and says the secret inside. The door knows
nothing of who came but what they hold, which is how rights work here
anyway. Whoever comes to have the door's key later cannot read what was
recorded before. Every frame is sealed with a number that goes up, so one
that was changed, left out, sent again or moved does not open, and the link
is over (`tests/links.skep` does each, and poses as a door).

- What is to be seen from outside: who speaks to whom, when, and how long
  each frame is. The count before a frame is not sealed, and a changed one
  only ends the link.
- One thing is not as Noise has it: its messages have at most 65,535 bytes,
  and a frame here up to 64 MB is sealed as one. The cipher allows it.
- A secret is as safe as the environment that has it. A door's key, the
  addresses and what a journal wrote down are in the environment's files as
  they are, so those are to be kept as a password is.

*Whose work it is.* A cipher of our own making is what nobody should trust,
and TLS cannot be had in C99 without dependencies. So the four functions of
bytes (X25519, BLAKE2b, and ChaCha20-Poly1305 both ways) are Monocypher's,
which is C99, public domain, and was audited. `src/monocypher.c` is its
version 4.0.2 with what is not needed taken out, 1,277 lines of 2,956: lines
were removed and none was changed, which `diff` with the original shows, and
it stays that way. `src/crypt.c` makes four primitives of them, which depend
on nothing but their arguments, so a rerun of a journal needs to know
nothing. What is said and when, the handshake, is Skep (`lib/noise.skep`),
and agrees byte for byte with the test vectors of two other programs
(`tests/noise.skep`).

*Why not all of it in Skep.* Since there are bit operations it could be: at
the speed SHA-256 has there, a megabyte in a second, it would be some
hundred times slower than the rest of a link. The better reason is that
these functions must take the same time whatever the key is, and code that
is interpreted, allocates and is collected cannot promise that.

**Where a door cannot be reached**, `open:over:` takes any connection: a
command's, which is how `ssh -W` carries a link. A tunnel that is there
already (`ssh -L`) needs nothing: the address is then the tunnel's own end,
with the same key and secret. Both were tried with OpenSSH over the
loopback of one machine.

**Letting go.** A link counts how often it was sent each reference and
says so when it lets go, so one that is on its way when the other lets go
is not lost: the count does not come out even. When nobody in this environment
holds the stand-in any more is something only the VM knew; a mirror
answers it now (`outsideReferences`). It is asked each time something
comes over the link or somebody looks at it. Over a link where nothing is
said, what was let go of last is held until something is. A ring through
two environments is never let go of, as between two vats.

**The end.** An end that opened a link and has nothing of the other's,
has given nothing and waits for nothing closes it. If the connection goes,
at either end, every promise that waited is broken with `#lost`, and so is
what is sent later. The host has the machine look whether the other is
still there (TCP keepalive, about a minute), so one that was switched off
is found out. No message is sent again: one that was sent and not
answered may or may not have been done, and only the program can say what
to do about it. An address outlasts all this.

**A question may never be answered**, and there is no limit on that, as
there is none between vats. Only the wait of a statement has one (five
seconds), so that a prompt comes back.

**The journal** needed nothing. What comes from another environment comes from
a port. The run of an environment that talked to two others is rerun alone, to
the same file (`tests/links_apart.skep`).

**What it costs** (31 December 2026, on the Linux machine, two processes
over TCP): 0.18 ms from asking to answer, where another vat answers in about
0.001, and 0.15 before links were encrypted; a string of a megabyte there,
compared and answered in 14 ms, 9 before. To shake hands takes one,
both ends together. A number in an array takes 4 microseconds, there and read. Most
of it is Skep code that writes and reads text.

**Not there.** A message to a promise waits here until the promise is
settled and only then goes over, so `(maker <- make) <- use` is two round
trips; the other end could be told to send it on (promise pipelining, as
in E). Two environments that a third introduced to each other go on talking
through it. An array that holds itself does not cross, and one that is in
a message twice arrives as two. A link is not opened again by itself. Code
does not cross: an object is always a reference, and to send one is what
packages are to do.

### An environment that stays up

The first step of the living system (`ROADMAP.md`, L1): a process that
holds one environment and is not restarted, and others that speak to it.

    skep --serve PATH [--journal FILE] [--load FILE] [--threads N]
    skep --ask PATH -e "3 + 4"      (or a file, or nothing: a prompt)
    skep --ask PATH --stop

**One thing is asked of a server: evaluate this.** The text is run as
statements at the top level, and the answer is what a prompt would have
shown: what the statements printed, each statement's result, an error
with its trace. Looking into an object, defining a method, going back to
a turn the debugger kept are not requests of their own, because each is
already Skep code (mirrors, `addSlot:`, `debug`), and behaviour belongs
in Skep code (invariant 7). An editor or an agent's tools make their
verbs out of expressions. When they need answers with more shape than
text, an object in the environment will make them (`lib/json.skep` is there
for it); the host will not learn JSON.

**Frames.** A request and an answer are each a line with a word and a
count, then that many bytes:

    eval 5\n3 + 4          ok 2\n7\n

`eval` is answered `ok`, or `error` if a statement failed (the bytes say
how); `stop` ends the server. A count, because source has lines and
quotes of its own and nothing then needs escaping; a line of text before
it, so that the exchange can be read and typed by hand.

**The serving is Skep code** (`lib/serve.skep`). It was C in the host
when first built, and is now three kinds of vat:

- one waits at the socket, and gives each asker a vat;
- an asker's vat reads a request, sends it to the evaluator, and writes
  the answer when the evaluator's promise has it. It reads in one turn
  and answers in another, so it waits for nothing in between, and when
  it reads it waits alone (see Sockets). When its asker has gone it ends
  itself: it was only for that asker. (It did not at first, and an environment
  kept one idle vat for everyone who had ever asked it anything.) What
  is left is the record every ended vat leaves, about 8 KB;
- the vat the server was made in has the *evaluator*, which runs the
  statements. It is the vat whose top level is spoken to.

`--serve PATH` is the host evaluating `(traits server on: lobby sockets:
sockets environment: environment) serveAt: 'PATH'` and then running the
environment for as long as it serves. What is left of the server in C is that,
the check that nobody serves there already, and taking the socket's name away.

What made it possible, each of which is there for its own sake too:

- *A statement compiled in Skep.* The compiler in Skep had the whole of
  the compiler then in C but its entry for the top level, where an assignment
  to a name nobody has makes the name. `statement:from:` is that entry,
  and `run:in:` makes the method (the VM checks it, as it checks any
  method made from parts) and runs it in a lobby, where it is kept as
  `doIt`, the name Smalltalk has for it.
- *Where a vat's printing goes.* `print` wrote straight to the host. It
  now asks the vat (`_Output`, one of the vat's well-known objects,
  which a mirror reads and sets) and, if there is an object there, sends
  it `nextPutAll:`. The evaluator puts a stream there while statements
  run. It is one of two primitives that expose a word of state; what is
  done with it is Skep code. It is each vat's own and is in a saved
  image.
- *Streams* (`lib/stream.skep`), for the text an answer is built from.
- *`environment exit`*, by which an environment tells the program that holds it
  to end: what `stop` comes to.

**What a statement from outside may do.** Its method is made from parts,
so it cannot name a primitive: the VM refuses the method. That is the
rule for all code that arrives while the environment runs, and a served
environment is where such code arrives. `<-` is not naming one: the two
primitives it is compiled to are let through for made methods, since they are
what that syntax means, give nothing a method the VM compiled does not have,
and check what they are handed. (Finding that out turned up a method
made from parts being given one word of stack too few when its deepest
moment was an assignment to a slot of self; the VM's own count left out
the word the setter needs. The slack every context has covered it.)

**When an answer comes.** When the request's statements have run: not,
as at the prompt, when everything they set going has finished. A promise
is shown before it has its answer. The prompt shows a promise with its
answer because it waits, and a served environment cannot wait, since it is
never done. Each statement has a turn of its own in the evaluator's
vat, and requests are run one after another, each to its end, however
they arrive: what two askers send is never mixed.

**A statement that fails is kept**, as at the prompt. Serving tells the
vat to halt (`haltOnError:`), and the evaluator runs a statement with
nothing around it to catch a failure, so the turn that fails is a
halted turn like any other: `debug` at the top level, for whoever asks
next. An asker reads it, mends what was wrong, and `debug retry` has it
go on; since it goes on inside the evaluator's method that was running
the statement, what the statement answers is shown to the asker who
said `retry`. This is Skep code throughout (`evaluateInTurns:` in
`lib/serve.skep`): a turn for the statement, and a turn after it that
looks at what became of the first, which is either done or kept. The VM
was not changed.

Three things follow from how little is new. The methods under a kept
statement are the evaluator's, and `debug stack` shows them. A
statement the VM will not make a method of (it names a primitive) never
ran and has no turn: its method is made before its turn, and the
refusal is only reported. And the VM keeps eight halted turns for a
vat, after which a turn that fails is not kept at all; an environment that
serves agents would fill that in minutes with turns nobody will look
at, so the evaluator gives up the oldest and keeps seven, leaving room
for the next. Which turns are worth keeping is a policy, and is Skep
code.

`evaluate:` is still there and still runs a text in one turn, catching
what fails: for code that wants an answer now and nothing kept.

That is soon, whatever else the environment is doing, on one thread as on
several: a vat is set down after a slice, and a vat that asks a port is
answered when its go comes round (see Order). Measured with a vat
working out `fib: 32` (0.85 s) on one thread, with a journal: the asker
who started it was answered after 0.009 s, and the next asker after
0.009 s. When a turn ran to its end and ports were answered only when
nothing else could run, which is how this was first built, the first
asker waited the 0.85 s.

**Where.** A socket of this machine's, in the file system, made for its
owner alone. Who may open the file may speak to the environment, and nothing
is reachable from another machine. What is for others is published at a door
(Links between environments).

**The journal needs nothing new.** What an asker sends reaches the environment
as what a socket answered, which the journal writes down like any
port's answer; so a server kept with `--journal` and started again has
what it was told (`tests/serve`), by reading its requests again from the
journal. The vats that waited at sockets then find their sockets gone
and end, and the host starts the serving afresh.

**The asker's side in Skep.** `traits asker` (`lib/serve.skep`) is the
other end of the frames: `(traits asker at: path sockets: sockets)
evaluate: text` answers whether all went well and what a prompt would
have shown. Each thing asked is a connection of its own, so an environment
that was stopped and started in between is found again, and nothing is
sent a second time: an `eval` that may have run is never repeated.

**Over MCP.** A model's program (an agent, an editor) reaches the environment
as any asker does. `tools/mcp.skep` is a Skep program its client starts;
it speaks MCP on its input and output and asks the environment at its socket.
Nothing was added to the environment for it and nothing to the VM: the side of
MCP that offers tools is a library (`lib/mcp.skep`), the asking is
`traits asker`, and the program is the two joined, with a text that
tells a model what Skep is.

- *One tool, `eval`*, because the environment is asked one thing. Looking at
  an object, defining a method, reading a kept turn are Skep code, which
  a model writes as a person does; it is told the language in the
  server's instructions and looks around with mirrors.
- *A statement that fails is an answer.* The protocol has two ways to
  say something went wrong: an error of the exchange, and a tool's
  answer marked as an error, which is the one a model is shown so that
  it can try again. A failed statement, an environment that is not there and
  an argument of the wrong kind are all the second.
- *A tool is an object*: whatever understands `name`, `description`,
  `schema` and `call:`. `call:` answers a text, or `{ ok. text }` as the
  evaluator does. The server knows nothing of where its lines come from:
  it is given a line and answers one, so the same server can be at a
  program's input, at a socket, or in a test with no process at all
  (`tests/mcp.skep`).
- *Two generations of the protocol.* Until the revision of 2025-11-25 a
  client opened with `initialize` and a version was agreed for the
  connection. From 2026-07-28 nothing is opened: every request names
  its version under `_meta`, the server remembers nothing between
  requests, and it must answer `server/discover`. Clients of both kinds
  are in use, so the server answers both and tells them apart by the
  request. It remembers one thing, whether `initialize` has been said,
  because a request that names no version is right only after it. The
  versions it names when asked, or when a request names one it does not
  speak, are the ones a request may name; the older ones are reached by
  `initialize` and are not in that list, so that a client is never sent
  to a version it cannot then use in a request.

It was tried with the protocol's own clients of both generations (the
TypeScript SDK 1.32, which opens with `initialize`, and 2.6 both finding
the version out and held to 2026-07-28): listing, calling, a failed
statement and a tool that is not there all came out as each expects.
Those clients are not Skep programs and are not in the repository, so
`make test` has the lines themselves instead (`tests/mcp.skep`, and
`tests/serve` for the program against a served environment).

Not there: resources and prompts (the tutorial would be a resource);
answers with more shape than text; stopping a call that is under way
(the notice that asks for it is taken and nothing is done); more than
one request at a time, since the program is one vat that waits for each
answer.

*At a web address* (`lib/mcpsite.skep`), with no program in between, the
same server is a path of a site. A request is answered with JSON and never
with a row of events, since nothing is said before the answer. What the
specification of 2026-07-28 wants in headers is compared with the message
and refused with -32020 when they differ, those that a tool's schema asks
for included; a method that is not there is 404, for a client of that
generation. An older one gets no session: the specification lets a server
have none, and then nothing is lost when the environment is started again. A
tool may answer a promise, here and on lines, so that tools in other vats can
be offered. The clients of both generations were tried with it (the TypeScript
SDK 1.32, and 2.6 held to 2026-07-28).

**Using tools of other programs.** The other side of MCP is
`lib/mcpclient.skep`, Skep code over a started command. What was decided:

- *Which generation a server speaks* is found out as the specification
  says: `server/discover` first, and `initialize` when that is refused
  with anything but one of the errors only a newer server has, or not
  answered. A newer server that is slow to start (it may be downloaded
  first) can answer the question after `initialize` was tried on it, so
  both answers are waited for then, and the older one's refusal is not
  taken for the last word.
- *Nothing is asked for ahead.* The client is one vat's and has one
  request out at a time. Whatever comes before the answer is seen to:
  notices are passed over, an answer to something given up on is passed
  over by its number, and what an older server asks of its client is
  answered (`ping`) or refused. A line that is no JSON is passed over
  too, since there are servers that greet.
- *A call is not made twice.* The specification allows a client to repeat
  what a server that ended had not answered. A list of tools is asked for
  again; a call is not, because nobody can say that it had not been done.
- *The list of tools is not kept.* A newer server says how long it is
  good for, and an older one sends word when it changes. Asking at each
  task costs one exchange and needs no clock.
- *The connection belongs to one vat.* A copied client would read the
  answers to the other's questions, so it notes which vat opened the
  connection and opens its own in any other. An environment that is loaded has
  numbers of connections that are nobody's, which is found out at the
  first write: nothing has been sent then, so it starts again.
- *The environment is not passed on*, because the keys to models are in
  it, and a server is usually somebody else's program.

It was tried with the two reference servers for files and for everything
the protocol has (`@modelcontextprotocol/server-filesystem` and
`server-everything`, both of which speak 2025-11-25), which are not in
the repository. `tests/mcp_client.skep` has the server of
`lib/mcp.skep`, and stand-ins written out by hand for what goes wrong.

*At a web address* (`lib/mcpweb.skep`). The client is the same; what is
another is what stands where the connection does. Each message is a request,
and what it brings is one JSON text or a row of events, both made into the
lines the client reads. The generation of 2026-07-28 wants the version, the
method and the tool's name in headers as well, and arguments that a tool's
schema marks with `x-mcp-header`; a tool that marks them wrongly is left
out, as the specification says, and a server that says headers are missing
is asked for its list and then asked again. The one before has sessions: a
404 means that the session is gone and that nothing was done, so there even
a call is made again. An answer of HTTP's own (401, 502) is handed on as a
refusal with its text. Tried with `server-everything` over HTTP too.

Not there: resources, prompts, what a server asks of a person in the middle
of a call, several calls at once to one server, signing in (OAuth; a key
that one has can be given), taking up a row of events again after an older
server broke it off (it is told as ended), and the transport of 2024-11-05.

Not built yet, in the order it is wanted:

1. (Done: a statement that fails is kept for the debugger.)
2. What other vats print later goes to the server's own output. An asker
   should be able to ask to be told.
3. A statement that never ends cannot be stopped from outside, and while
   it runs no other request is evaluated (the askers' vats go on
   reading).
4. The VS Code extension as an asker: evaluate the selection, save a
   method into the running object.
5. (Done: the asker's side, `--ask`, is Skep code, in `lib/prompt.skep`.)

### The prompt

`skep` with nothing to run is a prompt, and the prompt is a Skep
program in the environment it speaks to. The host says `traits prompt startIn:
lobby` and from then on only keeps the environment going. Nothing of a line
editor, of history, of a statement over several lines or of what is said
when one fails is in C.

**Two vats.** The vat whose top level is spoken to has an evaluator
(the one a served environment has), which compiles each statement with the
compiler in Skep and runs it in a turn of its own. A second vat has the
terminal (`traits promptTerminal`): it reads what is typed, hands a text
to the evaluator when its brackets are closed, and reads again when the
answer has come. The vat that is spoken to never waits for a key, so
what other vats send it while someone types, it takes. A person at the
prompt sees one more vat than they started: `environment vats` has it,
and it is `prompter terminal`.

**What the host gives.** The terminal, as requests of the console port:
whether there is one (`terminal`), how wide (`width`), keys handed over
as they are pressed (`raw`, `cooked`, `keys`, `keys raw`), a line that
is typed (`keys line`), text for standard error (`error`), and
`prompt`, below. A vat that asks for input when there is none is left
waiting as for a socket, and the others run: the host's loop has
standard input among what it polls. These requests are what a person
types now, so `--replay` does not answer them from a recording and
`--record` does not keep them; the journal has them, as it has
everything that enters an environment.

**Settled.** The C prompt ran a statement and everything that followed
from it before it showed the answer, because the host's loop returned
only when the environment had nothing left to do. That is why a promise was
shown as what became of it. Skep code cannot see that the environment is
idle, so the host answers one more request of the environment port,
`settled`, at exactly that moment: when nothing is left but vats that
wait, for this answer, for a socket, for input. The terminal's vat asks
it for the evaluator between a statement and its answer, since the vat
that is spoken to must not be the one that waits. It is a mechanism
and not a policy: who waits, and for how long, is Skep code's to say,
and a limit on the wait is on the roadmap.

**What is kept.** At a prompt a statement that fails on the spot is not
kept (its failing context is the statement itself: `turn context
isStatement`), as the host never kept one; a served environment keeps them
all, since there the next asker may be an agent sent to mend it. A step
that carries a statement past its end stops in the evaluator's method
that ran it; the evaluator sends the turn on and shows what the
statement answered. A promise that a statement answers is listened to,
so that one that breaks is shown and not also reported as an error
nobody heard. Other turns of the vat that were kept meanwhile (a block
that reacted to a promise) are announced after the statement.

**A prompt is in its environment.** A saved image has the prompt's vats in
it. The terminal asks the console port `prompt` before it shows or
reads anything, which the host answers only in a program that was given
nothing to run. So an image saved from a prompt goes on at that prompt
when it is loaded into one, history and all, and in a program that runs
a file from it the prompt neither speaks nor ends: it is as it was
saved. A journal of a session reruns to the same environment; the session's
lines are answers of the console port.

**Reflection.** `prompter` at the top level is the prompt: its
evaluator, its terminal's vat, `history`. `traits lineEditor` is an
object any program can make over a console, or over anything that hands
over keys and takes text, which is how `tests/editor.skep` tests it
with no terminal.

**Tested against the prompt it replaced.** The sessions in
`tests/prompt/` are what the C prompt printed for what was typed, on
both outputs and with the program's status; the Skep prompt prints the
same bytes, on one thread and several, at every allocation collected,
and in slices of seven units of fuel.

**Cost.** Starting is as fast as it was. A statement costs the Skep
compiler's time, about 0.6 ms for a hundred characters where the C
compiler took 0.015 ms; a prompt does not notice and a paste of
hundreds of statements does. The compiler is what is slow, and it is
the same compiler a served environment has always used.

**Still C.** `-e` and files are run by the host with the bootstrap
compiler, which the kernel-only build has nothing else for; that build
has no prompt, and says so. `--serve` checks in C that its path is
free.

### How a file is run

`skep FILE` and `skep -e TEXT` are run by the environment, as the prompt is.
The host sends one message, `run:how:` to `traits host`
(`kernel/host.skep`), and from then on only keeps the
environment going (`kernel/runner.skep`). The text of
a program is compiled in the environment like any other.

**Two vats.** The first vat, whose top level the text is for, has a
runner. A second vat has a reader, which asks the host for the text
(`text`, of the environment port), compiles a statement with the compiler in
Skep, sends the runner its parts, and when the runner says the statement
has run asks the environment port `next`: answered when nothing in the
environment is left to do, with whether to go on. The runner makes a method of
the parts, queues a turn that runs it (`run`), and a turn after it that
looks at what became of it (`ran`). So a statement has a turn of its
own, and all that follows from it has happened before the next, as when
the host ran statements itself.

Why two vats, where the host needed none: compiling in Skep costs sends
and memory (below), and a program may limit its first vat or look at
its heap. The reader's vat has the text and the compiler's garbage; the
first vat gets parts, already compiled, over the wire.

**What fails.** In a vat that does not halt the statement runs inside
`onError:`, and the runner says what went wrong on the spot (`report`,
of the environment port, which goes to standard error) and tells the host the
program failed (`failed`). In a vat that halts nothing catches the
error: the turn is kept, and `ran` finds it. A statement that failed on
the spot, in its own context, is given up, as the VM gives up such a
turn of the host's; one that failed beneath is kept for `debug`. The
host is told while a statement's turn runs in a vat that halts
(`statement`), so that of a kept turn of that vat it says nothing if
the turn is the statement's, and says at once, as before, if it is any
other. A statement that has a kept turn go on is over at that point and
continues as that turn; its promise is settled when that turn ends,
which is how the runner knows.

**Trust.** A file's statements may name primitives. Parts that name a
primitive are refused by `_MethodFrom:` (invariant 6), so there is a
second primitive, `_MethodFromTrusted:`, which lets them through and also
takes what no other parts may say of a method: that it protects, and
which primitive it does nothing but call. Naming it gives nothing away, since
only code that may name primitives can. The runner does not name it. It
is handed an object that answers `methodFrom:`, which `traits host` writes
out where the host asked for it: `(| methodFrom: parts = (
_MethodFromTrusted: parts ) |)`. Who starts a
runner decides what its text may do. The evaluator of the prompt and of
a served environment uses `traits mirror`, and theirs may not.

**What a program can see of it.** This is the cost of the runner being
in the environment and not in the host, and the list is kept here so that it
stays honest:

- There is a vat 1, the reader's, in `environment vats`; the first vat a
  program starts is vat 2. (It was so at the prompt already, where vat 1
  has the terminal.)
- `traits vat current doing` is `run`; `queued` counts the runner's
  `ran`; `exports` counts the runner, which the reader refers to.
- A turn limit on the first vat counts the sends with which a statement
  is started, 15 of fuel. The runner's own turns are a few sends each.
- A trace would show the runner beneath a statement. `trace`, of an
  error and of a kept turn, ends at the statement; `wholeTrace` and
  `wholeStack` have the rest. A statement's context answers nil for its
  sender.
- Between vats, the order in which things are printed can differ from
  what it was: the first vat has two more turns to a statement, and its
  reactions to other vats' answers come after them.
- The first vat's memory holds a statement's parts until it next
  collects: an array of numbers for the code, eight bytes to the byte.

**Saved images.** A reader that is in the middle of a file when the
environment is saved is in the environment. A program that loads the
environment and runs a text of its own answers that reader's `next` with 0
until it has started its own, so the statement that was saving comes to its end
and the rest of the other program's text is not run.

**The journal** holds the text once, as the answer to `text`, and a
`next` for each statement; the statements themselves no longer enter
the environment from outside. A rerun compiles them again, in the environment.

**What it costs.** Measured on 29 December 2026 against the commit
before (`bench/results-2026-12-29.txt`). The compiler in Skep took
about 1.2 microseconds a character then (0.4 to 0.9 since; see The
compiler in Skep), the one in C 0.14. For the
benchmarks, which are a few hundred characters each, that is under a
millisecond, and none of them moved by more than the machine's noise. A
program starts 0.1 to 0.2 ms later. A text of 100,000 characters takes
0.12 s to compile where it took 0.014. The suite is what moved:
`make test` from 152 s to 265 s, all of it in the mode that collects at
every allocation, where the reader's vat now compiles every statement
of every test. The C is no smaller for this: about as much came in (the
trusted way of making a method, what the environment port is asked) as went
out (the host's loop over statements, its printing of results).

**What stays in C, having been tried in Skep.** Settling a promise:
taking its outcome, following another promise, serving those who wait.
It was written in Skep on 30 December 2026 and run by the VM in a turn
of its own (branch `promises-in-skep`). It worked, every suite passed,
and a round trip between two vats that waits on its answer took 65%
longer, for a VM 120 lines larger: the logic is some 120 lines of C
over structures that are in the heap already, and Skep code needs more
primitives than that to reach the queue, the mailbox and the wire. The
line this draws: what is policy and runs seldom (a prompt, a runner,
a compiler, an agent) belongs in Skep and is worth some speed; what is
mechanism on the path of every message stays in C, and is made
visible instead.

**The mode that collects at every allocation** is where that time went,
and it was given back the next day. `--gc-stress` is a way of testing
the VM: a C function that holds a value across an allocation is found
out when every allocation moves every object. Two things in it were
done over and over to no purpose. The reader ran the compiler in that
mode for every statement of every program, which `tests/compiler.skep`
does once; so a vat can be spared (`aVat spare:`, `isSpared`), and the
reader spares its own. It is Skep code that says so, and the flag is
part of the vat's record in a saved image: the collector then runs at
the same moments in a rerun, which matters where vats pass references
(above, One state, one file). And every start of a program that
compiles the kernel made the built-in objects in that mode, 0.4 s a
start, which needs testing once; `SkepConfig.gc_stress` is 2 to ask for it
(`--gc-stress-boot`), and the suite does, once for each build. `make
test`: 152 s before the runner, 265 s with it, 130 s now.

### Code that hardens

Decided in December 2026, after weighing six proposals for what a
language of this kind could do that none could before models wrote
code. What follows is the stance; `ROADMAP.md` has the order.

**The stance.** New behaviour may begin as a model's guess, and the
system's work is to turn a guess into ordinary code: write it once,
check it against something, keep with it the reason it exists, and take
it back when it proves wrong. After that it is a method like any other
and costs what a method costs. Four things Skep already has make this
safe to do while a system runs, and are why it belongs here:

- code that arrives at run time can name no primitive and sees only its
  receiver and its arguments, so a method a model wrote can do what the
  object it was written for can do and no more (invariant 6);
- a model's answer is something that entered the environment, so it is in the
  journal, and a rerun asks no model (invariant 5);
- a vat is a place apart, with its own memory and limits on fuel and
  memory, which is what a trial needs;
- a turn is atomic: nothing else in the vat sees a change half made.

**What checks a guess.** A method is as good as what it was checked
against. One declared with examples was checked against them. One that
an open agent did not understand has only its name: it compiled and ran
once without failing. That is the weak place, and the plan is about it:
the reason for a method (its intent, examples that must hold) is kept
as part of the method, for hand-written ones too; a written method
says where it came from and what it passed; and one that has passed
nothing is provisional and is taken back when it fails (done:
"Provenance" and "A provisional method that fails", section 7).

**A trial is a vat.** Trying a change with the real objects, and going
back if it is no good, are one mechanism: a vat copied as it stands
(done: "A vat forked", section 8). The copy is run under its own
limits; what comes of it is sent back, or the copy is let go. An
attempt that is undone inside one vat is the same with the copy kept as
the way back (done: "An attempt", section 8). What a vat sent during
the attempt had not gone out and is dropped. What it asked of a port
was done: a file was written, a model was asked. So an attempt says
which ports it may ask, and the rest are refused while it runs.

**Names** (done: "Open agents", section 7). Two agents written apart
will not use the same names.
Lookup stays exact all the same: which method runs for a send must not
depend on a model, and a model that guesses wrong about which method was
meant would be wrong silently. The help is given once, where it can be
read: when a message is not understood the synthesiser is shown what the
receiver does understand and why, and may write a method that passes
the message on. It is a method, with source, in the journal. And an
object can be asked, across vats and environments, what it offers.

**Not taken up.** `become:` as a message: a method replaced in a
prototype is seen at once by all that inherit from it, which is most of
what it was wanted for. Syntax that agents change: a dialect is one
more language for a model to be taught, and what new syntax is usually
wanted for, control, is already messages and blocks here; it stays
possible, since a compiler is an object that answers parts and the VM
checks parts whoever made them.

### Defining Skep in itself

The aim is a system defined in itself: the compiler, the bootstrap and the
environment as Skep code in the environment, which the environment can read and
change. "Bootstrapping a Smalltalk" (Casaccio, Ducasse, Fabresse, Arnaud
and van Ryseghem, Smalltalks 2011) sorts out how Smalltalks get there, and
its terms are used here.

**Words.** The *kernel* is the least set of objects, written in the
language, from which the rest can be defined: for Skep, the files of
`kernel/`.
The *bootstrap* is the process that makes a kernel from its description.
It has three parts: the *specification* (the kernel's source), a *loader*
(a compiler), and a *computing kernel*, which is whatever runs the loader
and need not be the thing being built. The VM is none of these.

The kernel is fourteen files, one for each kind of object, 578 lines
together: objects, booleans, numbers, blocks, strings, arrays, errors,
ports, vats, the environment, the debugger, promises, mirrors and resolvers.
On top of it four libraries are built in (`lib/`): agents whose methods
a model writes, Smalltalk's names, dates and times, and the compiler. The
kernel does not need them. `make test` builds a program with the kernel
alone (`make LIBS=`) and runs on it every test that is not about a
library, so the kernel cannot come to depend on what is built on it
without a test saying so. The built-in objects of that program are 81
KB, where with the libraries they are 216, of which the compiler is 79.

The kernel and the libraries are still compiled into one text and one
boot image, and where this document says what "the kernel" holds, shares
or costs, it often means all that is built in.

**Where Skep stands.** It is built from source at every build, which the
paper counts as the important property: the starting state is known, the
code that sets the system up runs every time and cannot rot, and a deep
change (the layout of an object, the bytecodes) is made by building again
and not by operating on a live image. Of the Smalltalks the paper
surveys only GNU Smalltalk does this, with a compiler written in C for a
loader, and until 31 December 2026 Skep did it the same way. The paper's
complaint about that was Skep's too: changing the language meant changing
C, and the process could not be read or changed from inside. Now the
loader is `traits compiler` and what runs it is an earlier Skep (The
build, below).

**What to keep.** A Smalltalk traditionally grows by changing an image
and saving it, and after some years nobody can make that image from
nothing. Skep can now save environments and must not go that way: the source
of the kernel stays the definition, and an image is something made from
it. That a saved image is refused once the kernel has changed
(Saving a running environment) is a limit, and it is also what keeps this true.
What carries a running system over a change of the kernel should be the
journal, put into an environment built from the new source, and not surgery on
the old environment. That needs a replay that is placed by where the
environment comes to rest, not by fuel, since new code uses other amounts of
it.

**What the VM asks of the kernel.** The paper's Smalltalks keep an array
of the objects the VM knows by name, and say that filling it is where
hidden agreements come out. Skep's is `wk` in `src/vm.h`. The VM makes
the empty objects under `traits` (`object`, `number`, `integer`, `float`,
`string`, `symbol`, `array`, `block`, `nil`, `boolean`, `true`, `false`,
`port`, `error`, `far`, `promise`, `vat`, `environment`, `context`, `halt`),
the top level with `traits` in it, and the shape of an error (`message`,
`trace`, `summary`); the kernel fills them and makes every other object
itself. Once the kernel has loaded, the VM looks up two
methods in it and refuses to start without them: `traits vat
deliver:to:with:`, in which every delivered message starts, and `traits
halt answer:`. It sends five messages by name: `printString`,
`notUnderstood:with:`, `unwritten:with:`, `failed:in:`, `ended:`. The
command-line host sends `traits host` what it has to say (`begin:`,
`run:how:`, and what the prompt and serving add). The other direction is
the table of primitives, which only the kernel may name. This list is the
whole agreement, and it is what a kernel written from nothing would have
to meet.

**The loop that makes it sound.** The paper's bootstrap creates stubs for
`nil`, `true`, `false` and the classes, fills them, compiles the methods,
and writes the image. Skep has fewer knots to untie, having no classes
or metaclasses, and it has one thing those systems lacked: a written
image is the same bytes from any build. So, the compiler being Skep
code, the test that it is right is a comparison of files. The Skep
whose kernel it compiled compiles the kernel again and must write the
same image.

**The verifier.** The interpreter trusts a method. It does not ask at
each instruction whether the stack has room, whether a variable's number
is one the context has, or whether a literal is what the instruction takes
it for. That was sound while the only maker of methods was a compiler
inside the VM. A compiler in the environment can be changed from inside the
environment, by a person or by an agent, and the VM must stay whole whatever it
produces. So before a method made outside the VM may run it is checked
(`src/verify.c`), and one that passes cannot make the interpreter read or
write outside a context, a method's code or its literals:

- its stack never goes below empty nor above what the method asks for,
  less the three words the VM keeps for itself (`STACK_SLACK`: two to turn
  a send into `notUnderstood:with:` where it stands, one for an
  assignment to a slot of self);
- every instruction is whole and every jump lands on one;
- a place reached two ways is reached with the same depth of stack;
- the code cannot run off its end;
- each literal is what its instruction takes it for;
- a variable of an enclosing method is one that method has, and only a
  block's code reaches outward;
- a primitive exists and gets the arguments it takes.

It is decided (December 2026) that the check is in C and can be switched
off (`SkepConfig.verify`, `--no-verify`), for when a build is trusted and
the check is in the way. It is built before anything needs it, and tried
the other way round: with `--verify` what comes with the program is held
to the same rules, and one of the suite's three modes runs so, so the verifier
passes every method of the kernel, the libraries and the tests. Its rules
are tight: allow one word of stack less, or one variable fewer, and the
kernel does not load. What it must refuse is tried below.

**A method as parts.** `_MethodParts` gives a method as an array, and
`_MethodFrom:` makes a method of one (`src/parts.c`; `partsOf:` and
`methodFrom:` on a mirror). The array holds the name, the counts of
arguments and temporaries, the flags, the code as bytes, the literals, the
names of the variables, the source, and what agents record (intent,
origin, status, examples). A block's code and the methods of an object
that the code makes are parts inside the literals, and so is the shape of
such an object, so nothing of the compiler's own material is handed out
as a value that could be put where it does not belong.

Three things are read from a method and never taken from its maker: how
much stack it needs, how many send sites it has, and the primitive it
does nothing but call. The verifier counts the first two and writes them
into the method, so they cannot be wrong. The third stays empty: a method
made from parts cannot name a primitive at all, which is invariant 6. The
bootstrap written in Skep will need a way to make methods that do, and
that way is not built; until then the comparison of what a Skep compiler
produces with what the C compiler produced is a comparison of parts,
which needs nothing to be made.

The tests take every method of every object in `traits` apart and put it
together: the 284 that name no primitive come back with the same parts,
the VM's own counts included, and the 191 that do are refused for that.
Then they change good methods: each byte of the code, in the method and
in the blocks inside it, to each of 25 values, and the counts of
arguments and temporaries. Of 2715 such methods the verifier refuses
2022; the 693 it lets through are run, 132 of them ending in an ordinary
error, and none does anything the sanitizers object to, in any of the
three modes. The backward jump is left out of the values, since it makes
loops that do not end. One rule came from writing this: a send site
belongs to one send, because two sends sharing a site would each be given
what the other looked up.

Two other ways for a method to come in are not checked: over the wire
from another vat, and from a saved image. Both are the VM's own bytes
today. A vat on another machine (M4) will make the first one matter.

**The compiler in Skep.** `kernel/compiler.skep` (a library until 29
December 2026, when it became part of the kernel and the compiler of
everything but the kernel, and on 31 December the only one there is) is
`traits compiler`, 1,500 lines of Skep. It was written after one in C, of
which this section still tells, because that is how it was tested. It reads the text of slots and answers the parts of a
method that makes an object with those slots. `slots:` takes whatever an
object can hold; `methods:` takes what the VM takes at run time, methods
written in full and no primitives; `objectFrom:` goes on to make the
methods and the object. `statement:from:` takes the next statement of a text for the
top level, where an assignment to a name nobody has makes the name, and
`run:in:` runs it in a lobby: what a served environment evaluates with.

It answers parts and never a method, and that settles who may compile
what. Parts are arrays, and anyone may make arrays; parts that name a
primitive are refused where parts become a method, by the VM, whoever
made them. So this compiler needs no authority and has none to guard,
and the rule that code compiled at run time cannot name a primitive
(invariant 6) does not rest on it. Its own `methods:` refuses a primitive
only so that the complaint names the line.

It was made as the same compiler again, statement for statement: one pass, code written
as the text is read, control flow inlined by trying and undoing, the
same literal tables and the same numbering of send sites. A compiler
shaped differently, one that built a tree first, could make code as good
that differed in a byte, and then nothing could be concluded from a
difference. Made this way it has a judge. For every method in the environment
(485 of them, its own included) the parts it makes of the method's text
equal the parts of the method the C compiler made, in all fifteen
places: code, literals, the blocks and objects inside, names, source,
stack, send sites (`tests/slow_compiler.skep`). It agreed on the first
run. Then the texts were damaged, one character at a time taken out and
one swapped with its neighbour, at every place of every method, and each
result given to both compilers as code is at run time: of 166,064 texts
both made the same methods of 109,103 and refused 56,961 in the same
words, the line included, and they differed on none. The suite keeps
every hundred-and-first of those (1,632 texts). `tests/compiler.skep` has
a method for each thing the language can say, in all three modes.

What the VM had to give for this was two primitives. `_Primitives` is
the table of primitives by name, as `_Opcodes` is for instructions.
`_StrAsFloat` reads a float from its digits: rounding a decimal to the
nearest double takes more than 64 bits of arithmetic, and the C library
has it. Everything else was there: strings by the byte, arrays, symbols.
A list that grows is a few lines in the library.

As first written it was slow: 112 sends to read a token, and the text read
about three times over, because looking ahead (is this `(|` an object? is
this block written out, so that `ifTrue:` can be a jump?) read tokens
again, as it does in C where reading costs nothing.

**It reads the text once** (31 December 2026). Every token is kept as it is
read, and with each opening bracket the number of the token that closes
it, so looking past a block is one step and going back is setting a
number. This is where the two compilers were no longer shaped alike: the
one in C read again. What they made was the same, and the comparison on
damaged text was made again for it, over every place of every method and
not a sample: of 553,820 texts both made the same methods of 358,344 and
refused 195,476 in the same words, and they differed on none.

What made the rest of the difference is not about compiling, and is there
for every program:

- *`past:from:` on a string*: the first place whose character is not in a
  set, by a primitive (`_StrPast:From:`). A set is an array with a place for
  each character up to the last that matters and one for all others, made
  once with `setOf:` or `setWithout:`. Spaces, comments, names, digits and
  strings are each one send where they were six or eight for a character.
- *`sized:` on an array* (`_ArrayFrom:Size:`): its first n elements with
  room for more or without the rest. Lists, streams and `copyFrom:to:` of
  an array use it.
- *A method that is one constant*, `isNil = ( false )`, runs without a
  context, as one that only calls a primitive does. It is recognised by
  its two bytes, by both compilers and where parts become a method, and
  given the primitive for that constant; anyone's method may be one,
  since it gains nothing by it but time, and the verifier checks that the
  claim is true.
- *`>` and `>=`* are primitives, as `<` and `<=` were. They were methods
  that asked the other number for `<`.
- *Assigning to a slot of one's own* (`n := n + 1` in a method) looked the
  slot up each time, a quarter of the compiler's time. A vat has a table
  of 64 entries now, by the object's map and the name, good until a shape
  changes or an object moves.

Together the kernel's text takes 0.41 microseconds a character where it
took 1.2 (with its comments), and dense code without comments 0.9 where
it took 1.2. About 180 sends a token are left, most of them reads of the
compiler's own slots; the one in C was three to six times faster still.

The built-in environment grew from 143 KB to 230, and starting
from it takes 0.15 ms longer (1.9 ms from start to exit, of which 1.3 is
the process). A vat that shares the built-in objects pays nothing, and
since the commit after this one every vat shares them until it changes
one (What vats share). When this was written the first vat had its own
copy from the start, which its collector copied each time, so a library
cost every program something though nothing called it: 2 to 3 percent
more instructions on the benchmarks that make many contexts, and 2 to 8
percent of CPU time (`bench/results-m2-supervisors.txt`; a first
measurement, by the clock, said 5 to 15 and was too noisy to say it).

Since 29 December 2026 everything goes through it: the statements of
a file (How a file is run), the prompt, a served environment, and the methods
a model writes (`parse:`, which answers the object or what is wrong
with the text). Running every program of the
suite through the one in Skep found two things the comparison had not,
because no method in the environment had them: a cascade inside an argument
of a message of a cascade was given the wrong number of arguments, the
count being kept where the inner cascade overwrote it; and a method
that is declared and not written could not be made from the parts the
compilers give it, so a declaration entered at the prompt was refused.

**The fixed point** (31 December 2026). `tools/kernel.skep` compiles the
kernel's text, and that of the libraries, with this compiler: it writes
every statement as the parts of its method. A VM started with `--kernel`
and that file makes its built-in objects from it (`src/load.c`: read a
value, make the method, run it) and compiles nothing. The boot
image it then wrote was the one the C compiler's kernel gave, byte for
byte, and it was at the first try but for two symbols of 4,000 that
wanted the same place in the table of symbols, where the one made first
had it; the table is laid out by what is in it now. Started from that
kernel, the same tool writes the same file again, which `make test`
checks.

The file is text, so it does not depend on the machine and what changed
in it can be read. A method of the kernel does not carry its source, which
is inside the program already; it says where in the text it is.

**No compiler in C** (31 December 2026). With that the C compiler had one
use left, to make the first kernel of a build, and it was taken out: 2,176
lines, the largest file there was. The VM has no compiler now. It has a
loader of 272 lines for what the compiler in Skep wrote.

*The build.* A compiler that compiles itself has to begin somewhere, and
it begins with `boot/seed.kernel`: the kernel and the four libraries that
`tools/kernel.skep` needs, compiled, 214 KB of text kept in the
repository. `build/skep-first` is the VM with the seed inside. It compiles
the kernel and the libraries as they are now (`build/kernel.parts`),
starts from those and writes the boot image, and `build/skep` is the VM
with that environment inside. The steps between the two take 0.6 s of a build.

*When the seed changes.* Seldom. Its compiler has to understand the text
of the kernel, and not to be the same. A change to the kernel, to the
libraries or to the VM's primitives needs no new seed: the file begins
with the names of the primitives it was compiled for, and their numbers
are translated. New syntax goes into the compiler first; `make seed` then
makes a seed that knows it, and after that the kernel may use it. A change
to the instructions that is more than an addition needs the same care:
the old seed has to run on the new VM once.

*What this costs.* The paper warns against a system that can only be made
from an earlier copy of itself, and there is an old argument why
(Thompson, "Reflections on Trusting Trust"): a compiler can carry
something from copy to copy that no source shows. Three things answer it
here. The seed is text, and says method by method what is in it. It is
checked at every build of the suite that the kernel compiled by the seed
compiles itself to the same bytes. And it can be made without itself: the
commit before the one that removed `src/compile.c` builds from C alone,
and its `skep-first --no-boot`, whose kernel the C compiler made, was
given today's kernel and `tools/kernel.skep --seed`. It wrote
`boot/seed.kernel`, byte for byte. (`make seed` writes the same with other
numbers for the primitives, since two of them went with that compiler.)
The same can be done again for any
later seed, as long as that old compiler understands the kernel, or
through the seeds in between.

*What holds the compiler to its word now.* It was compared with the one in
C to the end, and what the two agreed on is kept as sums: of the parts of
eighty methods of the kernel and the libraries (`tests/slow_texts.skep`), as
they stand and damaged at every fifth place, 7,432 texts in all of which
5,468 compile, and of the methods of `tests/compiler.skep`, which has one
for each thing the language can say.
A change to the compiler that is meant to change nothing leaves the sums
alone. One that is meant to change what it makes changes them, and then
it is the methods' behaviour that has to be looked at, and the fixed
point.

**What the host says** (`kernel/host.skep`). The host used to have a dozen
sentences compiled, by the compiler in C, at each start: `clock := traits
clock on: clockPort.` and what starts the runner, the prompt and a served
environment. It sends messages now (`skep_send`): a selector and some texts, to
`traits host`, which gets the top level as its first argument. What there
is to start is Skep code, and a library adds what it brings: the prompt
and serving add theirs. An object a
program was not built with (`clock` without `lib/time.skep`) is left out
and does not fail quietly.

The text of a file is trusted as the kernel is: its runner is handed an
object that makes methods with primitives. The host's statement could
name the primitive for that. A message cannot carry such a right, and
`traits host` is there for anyone to hold, so `run:how:` asks whether the
turn it is in was begun by the host (`_HostTurn`) and refuses in any
other.

**Not taken.** The paper also describes environments grown by running: a small
environment that fetches from a full one whatever it finds missing (Spoon). The
hook exists here, since a message that is not understood can already be
answered by a model writing the method. Fetching the method from another
environment instead is a use for remote vats (M4), and would suit a small board
beside a full system. It is not a way to define the kernel.

### How it is built

- A message between vats is bytes (`src/wire.c`): the sender writes its
  arguments out and the receiver reads them in between turns. Neither
  touches the other's memory, and each collects on its own. The same code
  copies the object a vat is started from.
- A vat's queue and its promises are ordinary objects in its heap. A
  mailbox of bytes is the only thing two vats both touch.
- A delivered message starts in a kernel method that performs it, so it
  goes through the same lookup and the same hooks as an ordinary send. A
  declared method of an agent in another vat is written on first use there.
- The first vat has the kernel from the boot image. Every later one starts from a copy
  of the first one's memory taken just after, with the pointers moved.
  Starting a vat takes about 50 microseconds. Its heap starts at 234 KB,
  of which the kernel fills 117 KB.
- A halted turn costs nothing to make: the turn's state was already a
  chain of contexts in the heap, and keeping it is keeping a pointer. The
  interpreter records, where an error is raised, how the instruction could
  be run again and where a value would go in its place. Going on is a
  change of the running context inside a primitive; no primitive runs the
  interpreter (`src/debug.c`).
- The messages a vat object answers read the other vat's record and queue
  directly. That is sound while one thread runs every vat, since the other
  vat is then between turns or waiting. With several threads the asker
  will wait until nobody holds the other vat (section 8, Threads).


### The editor

An environment in the manner of Smalltalk's and Self's, in Skep, for the
environment it is part of (`lib/view.skep`, `lib/editor.skep`,
`lib/editpage.skep`). Decided 31 December 2026:

- *A browser shows it.* The environment serves the page with its own web
  server. The other choices were a window of the host's, which is a graphics
  library for each system and a great deal of C or of primitives, and the
  terminal. A browser is on every machine, also when the environment is on a
  board without a screen.
- *The page is made in Skep.* What is shown is HTML made by the desk and sent
  as events; what is pressed comes back as the number of a block. The script
  in the browser (about 200 lines, `lib/editpage.skep`) puts HTML into the
  page without disturbing what is being typed, reports what was pressed,
  and colours text. It knows nothing of objects. No library is used.
  Webside, an editor in React for several Smalltalks, asks for some hundred
  addresses, most of them about classes, and would have been an editor that is
  not in the environment.
- *Outlines, not a browser of classes.* There are no classes. Self's
  outliner shows an object by its slots, which is what an object here is.
- *The environment is what holds the program.* What is changed is written down
  from the first change on, before and after, so that nothing is lost while
  there is no way yet to write the changes out as files.

**Who does what.** An object does not leave its vat, so what is shown of it
is made there: `aMirror outline` answers it as data, and `define:`, `drop:`
and `evaluate:` take text. Mirrors cross as far references and so are what
the desk holds, one for each outline. The desk is a vat of its own: while a
statement runs, the page answers. It holds the vats (`v traits` for a mirror
in each), and nothing of the VM is known to it that is not in an answer. As
all of it is said with `<-`, an editor could be in another environment over a
link; that is not made.

**What a button is.** Painting a part of the page makes HTML and a list of
blocks, and the page sends back the part, its version and a number. The
version goes up when the HTML changes, and what was pressed on an older one is
not done: the same number may be another button by then. A part is painted
again whenever something may have changed, and sent only if it differs.

**Who gets in.** The page has every power of the top level, so: it listens on
this machine alone; a key of 128 bits, made at each `open`, is told once in
the address and then kept as a cookie that scripts cannot read and that other
sites' pages do not send; the web server refuses names that are not this
machine's (a page elsewhere whose name is made to lead here) and what the
pages of other sites post. The page may load nothing from elsewhere and run
no script but its own, and what comes from objects is escaped where it is
painted, which is in one method.

**Opening it.** `open` has the machine's browser go there (`open` on a Mac,
`xdg-open` elsewhere; a command, so no primitive and nothing in the host),
if its console is a terminal, which was not reached with `ssh`, and there is
a screen. What a command is told can be seen by whoever else uses the
machine. So the browser is given a ticket in place of the key: it is as good
as the key the first time and nothing after.

**Halted turns** are asked of each vat that has any, by its mirror:
`turns` answers them with their contexts as data, and the turn itself as a
reference to be given back. Who has a turn go on becomes that turn, so what
the desk asked for may never be answered; it asks for the turns again at
once, which the vat gets to when the turn has stopped or is over.

**Filing out and in** (`lib/filing.skep`) is for source that stands by itself,
where a package has files it is tied to. An object is written by the writer
packages have, a method as an `addSlots:` to the object, which has to be found
from the top level by slots alone (a path that sends messages could make
another object each time). The changes are written as statements that do them
again. A file that exists and says something else is never written over: in a
folder of source, `shop.skep` may be somebody's work. Filing in is a statement
of the workspace like any other, so an error in the file halts there and the
rest can go on.

**The commands** are Smalltalk's, with its keys: do, print, inspect, debug,
accept. The page sends where the selection begins and ends, and the desk
takes from the text what is meant: what is selected, or the statement around
the cursor, which the compiler finds (a text it cannot read is taken by
lines). To select that, and to put what was printed after it, the desk sends
the page a place in a text, numbered as the question was, and the page does
it only if the text is still what it was. *Debug it* is `aMirror debug: aText`:
the statements in a block that halts first, so that stepping is the one there
is (section 11) and the VM has nothing new. What ran the block is not shown,
and a step past the end of the statements goes on by itself.

**Where a context is** is marked in its text (`lib/place.skep`): the message
it is about to send, or waits for, from what it is sent to until its last
argument. That is narrower than a line, and an expression over several lines
is marked whole. The VM has a place in the code and knows of no text, and a
method keeps no table from the one to the other: it would be in every method
of every environment for what is asked of a few, when something is debugged.
The compiler is deterministic, so the text is compiled again, by a clone of the
compiler that writes down for each message which part of the text it was made
from, and what comes out is believed only if it is the same code to the byte.
`tests/place.skep` does that to every method that is built in. A block's
method is found among those in the text by its code. Two that are written
alike are told apart by which of them is in the message that the method
around them waits for; if both are, nobody can say, and nothing is marked.
The page marks with the browser's highlights and not with the selection,
which belongs to who is writing. It took no C.

**Panels** (decided 1 January 2027). A program's own front end is an object that
is asked what there is to see of it, as an outline asks: `viewOn:` is handed a
view and puts things in it, and what comes of that is an array of arrays (`{
#button. 'Sell'. #sell:. { 2 } }`), which crosses. It was to be an interface of
the language and not of the page. So no HTML, no script and no style is taken
from a program: what it cannot say with the ten things a view has, a view has to
learn. In return a panel can be in any vat, a page cannot be made to do anything
by what a program shows, and something else than a browser can show it.

What a button does is a message to the object, by name, with what came with the
button or what is written in the fields. It is sent to a mirror on the object, or
for an object of another vat to the object itself, whose parent `traits panel`
answers the two messages the desk needs (`said`, `press:with:fields:`) with a
mirror of its own. `changed` tells who watches, and they ask; so however often it
is said, a panel is asked once at a time. Because a panel may change many times
in a second, what is pressed on an older version of that part is done, unlike
elsewhere: what the button means is in the button. The last fifty versions are
kept for that.

*Shut down* is the host's `exit`, asked for once every page has been told. A page
cannot end an environment by mistake: it is asked about, and the answer is
another button.

Not there: code run in a context (the VM has no such thing).

**Who has a message and who sends it** (`lib/find.skep`) is found by going
through the objects, from the first by their slots and by what arrays hold,
and through the literals of their methods' parts. No table is kept: the VM
has none, and one made in Skep would have to hear of every change. All that
is built in is some 140 objects with 3000 slots, which takes 30 ms. Whether
an object was met before cannot be told by its address, which changes and
is never shown (invariant 5). So those met are kept under a number made of
their slots' names and of the numbers and texts in them, and compared with
`_Eq:` with those of the same number, a hundred at most.

### Packages and source

Decided 1 January 2027 (`lib/source.skep`, `lib/package.skep`).

**A package's file is a program.** No syntax was added, and no word for what
is public or imported. A statement runs with the package's own top level as
self, an object with one parent, `given`, that has what it was handed. Names
made there are its parts. `load:` answers another object, with the offered
ones as constants, since the top level itself leads to what the package was
given.

**The environment has the objects, the package the text, and the two are
compared.** The other way would be to note each change as it is made, as the
editor does. But slots are changed at the prompt, by a program and by a model
as well, and what is not noted is lost without a word. A method is the same if
its source is, a constant if it holds the same object or what is written the
same way. An assignable slot is never compared: a store into one is what
programs do, and no one can tell it from a decision.

**The text is changed where it says something, and not made anew.** What is
made from objects alone loses comments, order and layout, which are half of
what source is for. `traits sourceReader` is the compiler with three methods
put around its own (`parseObject`, `parseSlot:`, `parseDefine`), which note
where each object and slot begins and ends; so there is no second grammar
that could disagree. A slot is known by the names that lead to its object, and
what has no such path (an object in an array, one that a message made) is part
of the slot it is in. After a write the two are compared again, and if they
differ the text goes back to what it was and that is an error.

**What can be named where.** A slot initialiser runs while its statement does,
so it can name only what earlier statements made. A writer knows which
statement makes what, and puts the rest in an `addSlots:` at the end. Cycles
are closed that way too.

**An update is a set of slots**, those the two texts have differently. So an
environment that has been running for weeks takes in a new version without
losing what its objects hold. It is done in an attempt ("An attempt"), all of
it or nothing.

**The names** are those Smalltalks have for a package: Cuis has *Save* and
Monticello *Save*, *Load*, *Changes* and *Revert*, and so has this (`save`,
`load:`, `changes`, `revert`), with `reload` for files that somebody else
changed. *File out* and *file in* are not used: there they are for code put
into a file of its own, and a package here has files already.

**What it costs**: to load `examples/stock`, with what it needs, 11 ms; to
compare, 0.3.

Not there: a package in a vat of its own. That would be the wall `asks` is
not, since a vat that shares the built-in objects cannot change them, and has
what it is handed and nothing else. One thing is missing for it: `traits
environment vats` needs no port, so any vat can reach every other, and end it
(`ROADMAP.md`, L5). And: packages from elsewhere than a folder; two versions
of one package in an environment; an object that only an array leads to,
written twice when something new names it as well.

## Libraries from elsewhere

Written for Skep after what is good in other languages, not translated:
what they are made of there (classes, exceptions, threads) is mostly not
here. Each is a library and nothing depends on it but where it says so.

### Tests (`lib/test.skep`)

SUnit's ideas (Kent Beck, 1994): a case, a copy for each test, `setUp` and
`tearDown`, failures told from errors. What is different:

- A case is an object, and its tests are found by asking it what it offers
  (`offers`), so an intent (`= ? 'why'`) is the test's description.
- A slot that can be assigned is one slot however many objects inherit it.
  So the copies are made of a model that has the slots of all the cases it
  inherits from, or one test would find what another left in a parent's.
- There is no time limit. A test that waits for a promise is over when that
  is, and a file's next statement runs when nothing is left to happen, so
  what is not over by then never will be. That a test hangs is found out at
  once, and the same way each time.
- A check that fails in a turn after its test was over, because the promise
  was not answered, still counts against that test.

### Parsers (`lib/parser.skep`)

PetitParser's ideas (Lukas Renggli): a parser is an object that is put
together with others by messages, choice is ordered and goes back (a
parsing expression grammar), and a grammar is a set of methods.

- `from: in` is all a parser has to understand. It answers what it made, or
  one object that stands for nothing; no failure object is made for each
  of the many places where something is tried and is not there. What was
  expected at the furthest place reached is kept with the text, which is
  what an error is about.
- A rule is an object that runs its method when it is first asked, once for
  a text. So rules may be recursive, a grammar need not be built before it
  is used, and one that is changed is a changed grammar.
- `flat` of a row of characters of one kind is one step for the VM (`past:`),
  which is most of what a scanner does.
- A left-recursive rule never ends, as in every parser of this kind; the
  vat's limits stop it. `traits expressions` is for what one is wanted for.

JSON by a grammar of forty lines (`tests/parser.skep`) reads 20 KB in 34 ms,
where `lib/json.skep`, written by hand, takes 9.

### HTTP (`lib/http.skep`)

Requests and answers are Skep: the head, pieces and lengths, events, being
sent on, what an address is. What carries the bytes is another matter.

- *`http:` goes by the socket port*, one connection for a request.
- *`https:` is carried by `curl`.* TLS cannot be had in C99 without
  dependencies, and unlike the encryption of links it cannot be made small:
  it is certificates, whom to trust, and forty years of other people's
  servers. `curl` is on every Mac and nearly every Linux. It is told to add
  nothing and take nothing away (`--raw --include --http1.1`), so the same
  Skep code reads what comes, and `tests/http.skep` runs every test both
  ways. `openssl s_client` would carry too, but the one a Mac has does not
  check whose certificate it is.
- *Nothing secret is in a command line*: address, headers and body go to
  the shell's input, the configuration by a pipe from there to `curl`.
- *A key can be named and not held.* `withKey: 'NAME'` has the shell put
  `Authorization: Bearer` and what the environment variable holds into `curl`'s
  configuration, by its `printf`, which is no command of its own and so is not
  seen among the processes. What the environment has is the name. An image, a
  journal, the editor and a model that looks around can then all be shown. The
  name is checked to be one, which also catches a key that was put there by
  mistake. Another server the request is sent on to is not told it.
- *How `curl` fared* follows what the server said, after a zero byte. A body
  may hold just that, so the last one is it, and what might be is held back
  until more has come.

What a client is attacked with is refused or left out: a line end in a
header, an address that two readers take for two servers (`\`, `@`,
spaces), `..` that leads out of what was allowed, also written with `%`,
going on from https to http, ten times in a circle, and headers for one
server told to another. `at:` and `only:` are looked at for each address,
also those one is sent on to. They go by names: what a name leads to is not
known here, so `only:` does not keep a server of somebody else's from
pointing at a machine inside. Give an agent `at:`.

**Promised.** `http promised` hands each question to a vat of its own.
An `http` holds no block for that reason: what it is limited to is kept as
data, since a block that goes to another vat with an object stays behind
as a far reference and cannot be asked there and then.

Not there: connections used twice, compressed answers (none are asked for),
cookies and HTTP/2.

### A web server (`lib/web.skep`)

**Three kinds of vat**, as for a served environment: the one that made the site
and has its blocks, one that waits at the door, and one for each
connection. A block is an object of its vat and cannot go elsewhere, and
that is what makes the site simple to write: one request at a time, no
locks, with the objects that are there. What crosses is data: the method,
the address, the headers and the body one way, the status, the headers and
the body the other. An answer that goes on is messages to the connection's
vat, in the order they were sent.

The door's vat waits in `accept` and hears nothing meanwhile. So it takes
one a turn and seats it in the next: by then it has heard who left.

**What is read is refused rather than guessed at.** A client takes what
servers send, but two programs that read one request in two ways can be
played off against each other, and there is usually another in front. So a
length and pieces at once, two lengths that differ, a space before a colon, a
header over two lines, no `Host` or two, are 400. A line is read with a
limit from the start (`lineWithin:`), and so are the headers together, the
body, and how long nobody says anything. There is no limit on how slowly
something is said; that is for what stands in front.

**The browser on the same machine** is how a server on `127.0.0.1` is
reached by strangers. A page can post to it without asking (so the `Origin`
is looked at, for all that may change something), and a name of the page's
own can be made to lead to `127.0.0.1` (so the `Host` is looked at). Both
are on unless they are turned off for somebody.

**A path** is taken apart before the `%` in it is read, `..` first of all, so
`%2F` is a character of a part and leads nowhere. For what `*` stands for,
which may be used as the name of a file, a part with a slash in it is no
fit.

**An error is told to who has the site**, with its trace, and to who asked
only that there was one.

Not there: https (it takes certificates, and curl, which does it for the
asking side, serves nobody), compression, HTTP/2, WebSockets, sending the
files of a directory, and knowing who is connected (the host does not say).

Measured on two cores with Node asking: 5000 requests over 20 connections
that are used again in 0.9 s, 10000 with a connection each in 1.6 s; the
environment grows to 14 MB with the first and no more with 30000 after them.

### Searching (`lib/search.skep`)

What Lucene does at its core, for hundreds or thousands of texts in the
environment and not millions on a disk: BM25 (Robertson and others, 1994), with
the usual constants, 1.2 and 0.75.

**Words alike and not stems.** A search engine cuts words down to a stem
by the rules of one language, and has a list of that language's words to
leave out. An agent is spoken to in any. So a word also finds those that
share enough threes of letters with it (Dice's measure, half or more, and
the same first letter), and those that have it in them, for less than the
word itself. That brings inflections, typing errors and compounds together
in any language written with letters, and now and then two words that have
nothing to do with each other (`they` and `the`); what is rare counts more,
so in more than a few texts that seldom shows. Of all the words of a text
that are like one that was asked for, the best counts and not their sum.
Languages written without spaces are found by whole runs of signs and by
parts of them, which is poor.

**The same everywhere.** The logarithm is computed in Skep, so that two
machines put the same texts in the same order; a C library's need not
agree in the last digit, and a rerun has to.

**Not there:** meaning. `car` does not find `automobile`. That needs a
model that turns texts into vectors, which a board with an NPU could run;
it would be a port, and an index of the same messages over it.

## 9. Planned, not built

**The debugger, the rest.** Evaluating an expression in a context. Stopping
at a chosen place (breakpoints). `thisContext`. Telling a supervisor that a
vat it supervises has halted.

**Vats, the rest of M2.** `freeze`, which will let records cross between vats
without becoming far references. Telling a supervisor when a vat it supervises
ends.

**Persistence, the rest of M3.** Dropping the part of a journal that a
saved image has made unnecessary. Stopping a rerun at a count of fuel, in
the middle of a turn, and stepping back from there. The journal as objects
Skep code can read. Starting straight from a saved image, without first
making a main vat. Saving the environment when the VM itself has to stop.

**Lineages (M4).** Versioned frozen traits with upgrade turns, and
content-addressed frozen objects.

**Environment.** The editor's outlines over a link, at a terminal and in a
chat.

**Substrates.** The VM described in a part of Skep and translated for a host that
has none, so that an environment can make what it runs on and move there. To be
explored: `ROADMAP.md`, "Skep makes its own substrate".

## 10. Open decisions

1. The final syntax and message names.
2. Whether indexing stays 1-based.
3. Integer overflow. Decided: integers have no end (section 2).
4. Errors. Decided in part: `onError:` catches them (section 4), and an
   error that ends a turn breaks its promise (section 8). Still open:
   cleanup on the way out of an abandoned block, and raising an object of
   one's own.
5. How much authority synthesised code gets. Today it has the full
   authority of the object it is installed on. That includes the object's
   synthesiser, and through it the port.
6. Garbage cycles that span vats. Current plan: vats have explicit lifetimes
   under supervisors, as in Erlang.
7. The name. Decided 1 January 2027: it stays Skep. No programming language is
   called that, but a small tool for sandboxing coding agents was published on
   PyPI as `skep` in November 2026 and installs a `skep` command.
8. Conditions. Inlined control flow accepts only `true` and `false`
   (section 4). The alternative is to fall back to a real send for any
   other receiver, which costs a little speed and keeps every object free
   to answer `ifTrue:`.
9. The notation for a declared method, `= ? 'description'` and
   `example:`, and the names `notUnderstood:with:`, `unwritten:with:`,
   `traits agent` and `traits openAgent`. All are placeholders like the
   rest of the syntax.
10. What probation should restrict. Today only the first call is a trial.
    Candidates: keep trying until approved, a fuel allowance per call, no
    access to ports.
11. The notation and names for vats: `<-`, `traits vat spawn:`,
    `whenResolved:`, `whenBroken:`. Placeholders like the rest.
12. Whether a plain object made only of data should cross between vats as
    a copy. Today only arrays do; an object becomes a far reference. Frozen
    objects (M2) are the planned answer. E's answer has two parts worth
    weighing then: objects declared to travel as copies, and guards on
    what a method takes and answers, so that what may leave a method is
    written in its header.
13. Errors nobody took. Decided in part: they go to the vat's supervisor
    (section 8). Still open: whether a vat with no supervisor should
    inherit the one of the vat that started it, and whether judging
    "nobody has asked" when the promise breaks is too early.

## 11. Known simplifications

- **The wall between vats is new, and has been tried by nobody but its author.**
  What it is for and what it leaves out is in section 8 ("What this does not do").
  A package that is loaded, and not started, still runs in the vat that loads it.
- A saved image is loaded only by the very program that saved it, and
  holds the copy of the built-in objects of each vat that took one. There
  is no way
  yet to carry an environment over a change of the kernel.
- A request to a port that was open when the environment was saved, or when a
  journaled program stopped, is made again, so the outside may see it
  twice.
- The prompt reads keys itself only while a line is being entered. What
  is typed while a statement runs is kept, but the terminal handles it in
  its own line mode until the next prompt, so text arrives whole and
  arrow keys among it do not work.
- The debugger cannot evaluate an expression inside a context. Stepping
  stops at sends and at turns of a loop, which includes reading a slot and
  every send inside the kernel's own methods.
- A context's variable names are the first given to each place. Blocks
  compiled in line that follow one another share places, so the second
  one's variables show under the first one's names.
- A halted turn shows the contexts of kernel methods along with the
  program's own.
- While a turn is halted the vat runs other turns, which see whatever the
  halted one left half done.
- Inline caches hold one entry. A send site that sees several kinds of
  receiver keeps refilling it.
- One epoch for the whole vat: any change to any object's slots, or to any
  parent, empties every cache.
- Within a vat `addSlots:` is still an ordinary message that any holder of an object
  can send. (From another vat it is refused.) Changing an object's structure should
  need a mirror, as reading it already does.
- The synthesiser's memory is a list searched by comparing whole requests.
- The misspelling check does not see the names every object inherits from
  `traits object`.
- A trial call that fails may already have changed the object or asked a
  port. Those effects are not undone before the next attempt.
- A written method that returns a wrong answer is accepted unless one of
  the declaration's examples catches it. Open agents have no declaration
  and so no examples.
- An example's arguments and expected value are whatever the expression
  computes; there is no shorter notation for a table of cases.
- Objects of two vats that refer to each other are kept for as long as both
  vats live: exports are given up by counting ("Giving up exports").
- An ended vat leaves a record of about 8 KB behind, because far
  references and vat objects name vats by number.
- A supervisor is not told when a vat it supervises ends.
- Finding whether an object is already exported is a search of the export
  table.
- A vat that changes one built-in object takes a copy of them all, 216
  KB, and its collector copies that at every collection from then on.
- A value nested more than 4,000 levels deep (a long linked list held
  through slots, say) cannot be copied into another vat.
- The command-line host finishes everything one statement started before
  it reads the next, so a script cannot yet have two statements' work
  interleave.
- Contexts are always heap-allocated.
- At most 255 literals per method and 64 arguments plus temporaries.
- Symbols are never collected.
- A character is one number of Unicode: what is written with several is not
  put together, and texts are not brought to one form before they are
  compared. Names in a program are written with the letters of ASCII.
- No radix literals, no character literals.
- Constant slot values live in each object rather than in the shared map.
  The caches above made this cheap enough to leave alone for now.
