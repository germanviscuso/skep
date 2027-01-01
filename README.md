# Skep

A programming language and virtual machine for agents.

Skep is a live object environment in the tradition of Smalltalk and Self:
each agent is a running object that can be inspected and changed while it
runs. The plan is for every agent to live in its own isolated heap, hold only
the capabilities it was given, survive restarts, and be able to ask a model
to write a method it is missing.

This repository is part way through milestone M2: agents in vats of their
own that talk by messages and promises, methods that a model writes on
first use, and a REPL. The running image can be saved to a file and gone
on with in another process, and a journal of what enters it makes a run
repeatable and lets it survive a crash: that is M3. `docs/LANGUAGE.md` is a tutorial: how to write
Skep and how it behaves. `SPEC.md` has the design,
`ROADMAP.md` the plan and `RESEARCH.md` the reading behind it.

## Build

A C99 compiler and `make` are all it needs.

```
make
make test
```

## Try it

```
$ build/skep
skep> 3 + 4
7
skep> counter := (| count := 0. bump = ( count := count + 1. ^ count ) |).
(| count. bump |)
skep> counter bump
1
skep> { 1. 2. 3. 4 } collect: [ :n | n * n ]
{1. 4. 9. 16}
```

Run a file with `build/skep file.skep`. At the prompt, the arrow keys edit
the line and recall earlier ones, and `exit` leaves. A statement can run
over several lines: the prompt waits until its brackets are closed, and
text pasted in is run as a whole.

The prompt is a Skep program in the image it speaks to
(`lib/prompt.skep`, with the line editor in `lib/edit.skep`): one vat has
the terminal and another is spoken to, so an image saved from the prompt
goes on at the prompt it had. The host hands over keys and nothing more.

`editor open.` answers an address for your browser: outlines of the objects
in every vat of the image, methods changed where they stand, a workspace,
and a list of changes that can be put back. It is written in Skep and part
of the image (section 19 of [the tutorial](docs/LANGUAGE.md)).

A package is a folder of source. An image loads it, changes it while it
runs, and writes what was changed back where the text has it (`packages
load: 'stock'`, in `examples/`; section 20).

`addSlot:` adds one slot to an object that already exists. What follows it
is the slot as it would be written inside an object, so a method goes in as
it stands:

```
skep> traits integer addSlot: isSquare = ( | r | r := self sqrt truncated. ^ r * r = self )
skep> 49 isSquare
true
```

When a statement fails beneath its first send, the prompt keeps the turn,
as a Smalltalk debugger keeps a process. It can be looked at, put right
and run on from where it stopped:

```
skep> shop := (| total := 0. add: price = ( total := total + price withTax. ^ total ) |).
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

`debug proceed: 5` goes on with a value in place of what failed,
`debug restart` runs the failing method again from its top, and
`debug terminate` drops the turn. `self halt` stops a turn on purpose, and
`debug step`, `debug stepOver` and `debug stepOut` take a halted turn
forward a send at a time.

There are no classes. An object is written out, or made from another with
`clone`. `new` is `clone` followed by `initialize`, for an object that
plays the part a class would:

```
skep> account := (| balance := 0. log := nil. initialize = ( log := { } ) |).
skep> a := account new.
```

Smalltalk's names work where Skep has its own for the same thing
(`shallowCopy`, `doesNotUnderstand:`, `respondsTo:`, `detect:ifNone:`), as
wrappers kept in `lib/smalltalk.skep`. Dates and times are in
`lib/time.skep`, and what time it is comes from a clock the top level is
handed:

```
skep> clock now
2026-12-26T04:41:36.216252+01:00
skep> (traits date year: 2026 month: 12 day: 26) addMonths: 2
2027-02-26
```

The compiler is in the image as well, written in Skep
(`kernel/compiler.skep`), and it is the only one: the VM, in C, has none.
It compiles everything you run (files, the prompt, what a model writes)
and the system itself, its own text included. It turns text into the code of methods, and the VM
checks that code before it makes methods of it:

```
skep> made := traits compiler objectFrom: 'double: n = ( n * 2 )'.
skep> made double: 21
42
```

A build begins with a kernel that was compiled before and is kept as text
(`boot/seed.kernel`), and the tests check that the kernel it makes, given
its own text, makes itself again byte for byte.

Vats share nothing they can change, so they can run at the same moment:
`build/skep --threads 4 program.skep` runs them on up to four threads,
with no change to the program. Without it the vats take their turns on
one thread, in the same order on every run.

The whole running system can be saved and gone on with later: objects,
vats, messages on their way, and the turns the debugger keeps.

```
skep> image save: 'work.image'
false
skep> exit
$ build/skep --load work.image
skep> counter bump
2
```

Images talk to each other, on one machine or across machines, and what they
say is encrypted. An object of another image is a far reference like any
other:

```
skep> (links listenOn: 7001) publish: shop
'skep://UJ6zOH1RqDoKFYSZcKZ4cofj9dywzT84tMts6sEvPG8@127.0.0.1:7001/UcYziAqOae40GjutKQVMzA'
                                        and in another image:
skep> shop := links open: 'skep://UJ6zOH1RqDoKFYSZcKZ4cofj9dywzT84tMts6sEvPG8@127.0.0.1:7001/UcYziAqOae40GjutKQVMzA'
skep> shop <- sell: 3
a promise for 7
```

An image can also be kept up, and spoken to from anywhere on the machine:
`build/skep --serve /tmp/hive` holds it, and `build/skep --ask /tmp/hive`
is a prompt for it (or runs `-e` or a file there). With a journal it has
what it was told after a restart. The serving is itself Skep code in the
image: vats that wait at a socket, and statements compiled by the
compiler in Skep.

An agent can be in the image too. `tools/mcp.skep` is an MCP server, a
Skep program, that gives a model's program one tool: evaluate statements
in the served image. For Claude Code:

    claude mcp add --transport stdio skep -- $PWD/build/skep $PWD/tools/mcp.skep /tmp/hive

The other way round, an agent uses the tools of other programs:
`traits mcpClient on: processes run: 'npx -y ...'` is an MCP client that
goes into an agent's `tools` like any object.

The top level holds `processes`, which runs the machine's commands
(`processes run: 'ls'` answers the status, the output and the time
taken) or starts one and speaks to it (`processes start:`), and `files`, which reads and writes its files; a program is told
what follows its file on the command line (`console arguments`). So
tools are Skep programs: `make bench` times the benchmarks against
Python, Lua and JavaScript (`bench/run.skep`), `make bench-against REF=commit`
builds another commit and runs them on the two builds in turn
(`bench/against.skep`), and `build/skep tests/run_threads.skep
build/skep` is one of the test runners. Each `make` ends by saying how
long it took.

`sockets` connects an image to other programs (`sockets listenOn: 8080`,
`aListener accept`, `aConnection readLine`). A vat that reads and finds
nothing waits by itself while the others run, so a server is a vat that
accepts and a vat for each connection.

`editors/vscode/` colours `.skep` files in Visual Studio Code; its README
says how to install it.

With `--journal FILE` everything that enters the system is written down
as it comes in: each statement, and each answer of the clock or a model.
If the process is killed, the same command goes on from where it was, and
`--rerun` plays any run again, up to any point, with no model present.

## Agents in vats of their own

```
skep> counter := traits vat spawn: (| count := 0. add: n = ( count := count + n. ^ count ) |).
a far reference
skep> counter <- add: 3
a promise for 3
skep> (counter <- add: 4) whenResolved: [ :n | n printLine ].
7
a promise for 7
skep> counter add: 1
error: 'add:' is not understood by a far reference; send to it with <-
```

`spawn:` copies the object into a new vat, with a heap of its own. `<-`
sends it a message and answers a promise straight away.

A vat is an object too. `traits vat start:` answers the vat itself, which
can be asked what it is doing and be stopped or ended, and it can be given
a supervisor that hears of errors nobody took:

```
boss := (| failed: anError in: aVat = ( anError message printLine. aVat end ) |).
v := traits vat start: (| trip = ( self fall ) |) supervisor: boss.
v state                                  "idle"
tell := (| go: far = ( far <- trip ) |).
tell go: v root.                         "boss prints the error and ends the vat"
v state                                  "ended"
```

The send is inside a method, where a send with no `^` in front of it is a
tell: it makes no promise, and its errors go to the supervisor. A send
typed at the top level keeps its promise as the statement's value, and
the error then belongs to whoever holds that promise, not to the
supervisor.

## Methods written by a model

A method can be declared with a description and no body. The first call
asks a model for the body, checks it, installs it and carries on.

```
synth := traits synthesiser on: model.
bot := (|
    parent* = traits agent.
    synthesiser = synth.
    greeting := 'Hello'.
    greet: name = ? 'Greet the person by name, using greeting'.
|).
(bot greet: 'Ada') printLine.
((traits mirror on: bot) sourceOf: #greet:) printLine.
```

The model is reached through a driver process. One for any server with an
OpenAI-compatible chat route is included. It is a Skep program, and has
`curl` carry the request:

```
SKEP_MODEL_URL=https://host/v1 SKEP_MODEL_NAME=a-model \
    build/skep --driver "build/skep tools/driver.skep" --record run.replies hello.skep
build/skep --replay run.replies hello.skep
```

The second command runs the same program again from the recording, with no
model present. The tests work the same way. Several models can be used at
once, on one server or on several (`SKEP_MODELS`; the tutorial, "Which
model").

A declaration can carry examples the written method must satisfy:

```
double: n = ? 'Twice n' example: (double: 3) = 6 example: (double: 0) = 0.
```

A method that exists can be written again for a reason, and kept only if
a check then holds. Each answer is tried in an attempt, which is undone
whole if it will not do:

```
shop rewrite: #sell: because: 'it sells more than there is'
     ensuring: [ (shop sell: 9) isNil ].
```

An agent that inherits from `traits openAgent` has a method written for a
message it does not understand. The model is shown what the agent
understands already, and may answer with the message passed on under
that name (`remaining = ( ^ self count )`), which is then an ordinary
method to read. The tutorial has both (section 13).

An agent can also be asked to get something done. Its methods that say
why they are there are its tools, and it is asked again until it has an
answer:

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

`ask:as:` answers a value and not a text (`as: #integer`, `as: #('yes'
'no')`, one of several objects). What a tool answers can stay in the image
with a name the model hands on, when it is long, an object, or nothing the
model should read; and with `coding = true` a model may write a piece of
Skep over its tools in place of thirty calls, which runs in a vat of its
own with nothing else in it.

Any other object can be handed to it as well, in this vat or another, and
so can another agent. A conversation (`ask:in:`) goes on from what was
said, and a memory is what an agent notes for later ones; both are
objects in the image and are saved with it. A crew is agents side by
side, each in a vat of its own, with limits on what each may use and a
budget for what they ask of models.

`make live` runs twelve programs that need a model and checks the results.
It asks the endpoint what models it has and takes the newest of each kind,
four at a time; `make live MODELS=list` shows which, and `MODELS="a b"`
names them. `tests/run_live.skep` says how to point it at an endpoint.
