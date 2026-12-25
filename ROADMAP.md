# Skep roadmap

State file. Update it when a milestone item is finished or the plan changes.
The design behind each item is in `SPEC.md`.

## M0: one vat, a REPL — done

- [x] Tagged 64-bit values, heap objects, maps
- [x] Per-vat copying collector, heap growth, `become`
- [x] Slot objects with constant, assignable and parent slots
- [x] Message lookup with delegation and a root fallback
- [x] Stackless bytecode interpreter with heap-allocated contexts
- [x] Fuel: run in slices, resume exactly
- [x] Blocks, closures, non-local return
- [x] Bootstrap compiler in C
- [x] Prelude in Skep: numbers, strings, symbols, arrays, booleans, blocks
- [x] REPL and file runner
- [x] Test suite run three ways, plus ASan and UBSan

## M0.5: a faster interpreter — done

- [x] Fuel counted at safepoints (sends and backward jumps) only
- [x] Inline cache at every send site, checked by epoch, key and parent
- [x] Methods that wrap one primitive run without a context
- [x] Conditionals and loops with literal blocks compiled to jumps
- [x] Benchmarks in `bench/`, with Python and Lua versions of each
- [x] Survey of current VM research in `RESEARCH.md`

## M1: synthesised methods

- [ ] Host ports: a vat asks the host for something and is suspended until
      the answer arrives
- [ ] Turn suspension at a send, resumed with the result
- [ ] `doesNotUnderstand` hook in `do_send` (marked in `src/interp.c`)
- [ ] The compiler as a primitive, so that source can become a method at
      run time
- [ ] Mirrors: slot names, kinds, method source, argument shapes
- [ ] Method metadata: source is stored already; add provenance and status
- [ ] Declared-intent methods (selector and description, no body)
- [ ] Open-world mode with a near-miss selector check
- [ ] Synthesiser capability, and a driver process speaking to a model over
      a pipe
- [ ] Cache of synthesised methods keyed by a hash of the request

## M2: many vats

- [ ] Several vats in one image, each with its own heap
- [ ] Far references and export tables
- [ ] Eventual send syntax, promises, pipelining
- [ ] Scheduler: a pool of threads, one vat on at most one thread
- [ ] `freeze`, and the shared space for frozen objects
- [ ] Inline caches moved from the method to a per-vat table, so that
      shared frozen methods are never written
- [ ] Per-vat memory and fuel quotas
- [ ] Supervisors and vat lifetimes

## M3: persistence

- [ ] Canonical serialisation of a vat
- [ ] Snapshot to a file; the same traversal as the collector
- [ ] Message journal per vat
- [ ] Deterministic replay from snapshot plus journal

## M4: lineages and remote vats

- [ ] Named, versioned lineages of frozen traits
- [ ] Upgrade turns with a migration block
- [ ] Content-addressed frozen objects
- [ ] Transport between machines; references break on partition
- [ ] Persistent references for reconnecting

## Later

- Polymorphic inline caches; finer invalidation than one epoch
- Quickened bytecodes for integer arithmetic and comparisons
- Constant slots in maps
- A compiled tier. `RESEARCH.md` sets out the candidates
- Contexts on a stack, made into heap objects only when captured
- Compiler written in Skep, living in the image
- Environment: wire protocol, MCP, web or terminal front end
- Optional type checking
- NPU and model drivers as capability objects

## Known gaps

- Errors cannot be caught in Skep code.
- No licence has been chosen.
- The syntax is a placeholder. See the open decisions in `SPEC.md`.
