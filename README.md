# Skep

A programming language and virtual machine for agents.

Skep is a live object environment in the tradition of Smalltalk and Self:
each agent is a running object that can be inspected and changed while it
runs. The plan is for every agent to live in its own isolated heap, hold only
the capabilities it was given, survive restarts, and be able to ask a model
to write a method it is missing.

This repository is at milestone M0: one agent's worth of VM, with a REPL.
`SPEC.md` has the design and `ROADMAP.md` has the plan.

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
