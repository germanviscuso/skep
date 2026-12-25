# Skep

A programming language and virtual machine for agents.

Skep is a live object environment in the tradition of Smalltalk and Self:
each agent is a running object that can be inspected and changed while it
runs. The plan is for every agent to live in its own isolated heap, hold only
the capabilities it was given, survive restarts, and be able to ask a model
to write a method it is missing.

This repository is at milestone M1: one agent's worth of VM, with a REPL,
and methods that a model writes on first use. `SPEC.md` has the design,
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
skep> counter := (| count := 0. bump = ( count := count + 1. count ) |).
(| count. bump |)
skep> counter bump
1
skep> { 1. 2. 3. 4 } collect: [ :n | n * n ]
{1. 4. 9. 16}
```

Run a file with `build/skep file.skep`.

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
OpenAI-compatible chat route is included:

```
SKEP_MODEL_URL=https://host/v1 SKEP_MODEL_NAME=a-model \
    build/skep --driver "python3 tools/skep-driver.py" --record run.replies hello.skep
build/skep --replay run.replies hello.skep
```

The second command runs the same program again from the recording, with no
model present. The tests work the same way.

`make live` runs three programs whose methods are all written by a model and
checks the results; `tests/live/run.sh` says how to point it at an endpoint.
