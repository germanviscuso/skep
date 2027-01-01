# The security model

What Skep isolates from what, by which mechanism, and what it leaves to you. It is an
object-capability system: authority is a reference, and there is no other way to have any.
[`SPEC.md`](../SPEC.md) ("The wall between vats") has the design and the alternatives that
were considered. [TOUR.md](TOUR.md#22-attacking-an-agent-from-another-vat) has three
sessions that attack it, which the tests run.

Skep is in alpha. An independent review of this model is a condition for 1.0
([`RELEASES.md`](RELEASES.md)) and has not been made yet, so code that you take to be
hostile belongs in a container or a virtual machine as well.

## Threat model

Three kinds of adversary are considered:

| Adversary | Example | Has |
|---|---|---|
| **Another agent** | an agent in another vat, or on another machine | a far reference to an object of yours |
| **A package** | code of others, started in your environment | a vat of its own, and what you granted it |
| **A model** | a model that was misled by what it read | the methods it may write, and the tools it may call |

Trusted are the VM, the kernel and the libraries (some 17,800 lines of C and as many of
Skep), the host program and the machine, and whoever can type at the prompt, reaches the
editor or connects to a served environment.

## The unit of trust is the vat

Within a vat everything is open, as in Smalltalk: an object can send any message to any
other object that it holds. Every boundary is around the vat. What you do not trust gets
a vat of its own.

Vats share no mutable memory. What they have in common is one frozen copy of the built-in
objects. Values cross as bytes, which are validated before objects are made of them.

## A message from another vat

The VM checks each message from outside before its turn starts. Messages over a link are
messages from outside.

| The name leads to | Result |
|---|---|
| a method | runs |
| a method whose name begins with `_` | refused: private |
| a slot that holds data, read or written | refused, whatever its name |
| a built-in method | refused, unless the library opened it |

Four consequences:

- **State cannot be taken or replaced.** An object keeps its capabilities in slots. If slots
  were readable by default, each would be a leak by default.
- **Reflection is not available remotely.** `slotNames`, `addSlots:`, `clone` and
  `rewrite:because:` are built-in methods. From outside, an agent has `ask:`, `ask:as:` and
  the methods you wrote.
- **Indirection does not help.** `perform:with:` is judged by the message that it carries. A
  message that was sent to a promise is judged where the promise resolves.
- **A refusal is an ordinary error** of the kind `#refused`, which breaks the sender's promise.
  The receiver's debugger does not keep it, so a sender cannot fill your prompt with
  suspended turns.

`(traits mirror on: x) reachOf: #name` answers `#open`, `#private`, `#slot`, `#closed` or
`#none`, so a test can hold the interface of an object to what you meant it to be.

The check is made by the VM, in C, with a cached lookup. Its cost was within the noise of
the message-passing benchmarks.

## No ambient authority

- A method sees its arguments, its temporaries, its receiver and literals. There are no
  globals.
- Files, processes, sockets, the clock, random numbers, models and the environment are
  *ports*, held by the top level. A program cannot make one.
- The built-in objects hold nothing powerful in a slot. A test (`tests/walls.skep`) walks
  from each by its slots, and fails if it arrives at a mirror, `traits`, a vat, the
  compiler, an evaluator or the environment.
- The list of all vats is answered only to the holder of the environment's port.
- Code that is compiled at run time cannot name a primitive of the VM.

## Code of others

| | `packages load:` | `packages start:granting:` |
|---|---|---|
| Runs in | your vat | a vat of its own |
| Trust it needs | as your own code | none beyond what it is granted |
| `traits` | all | without `mirror`, `vat`, `environment`, `compiler`, `evaluator` |
| Changes to built-in objects | yours too, and recorded | in its own vat only |
| Limits on fuel and memory | none of its own | the vat's, if you set them; also for vats that it starts |
| Removed by `packages remove:` | its slots | its vat, and every vat it started |

If a package asks for something that it was not granted, it is not run. The manifest says
what it asks for: read it before you grant it.

## Code that a model writes

- **A synthesised method** is installed in the agent, and **runs with the agent's authority**.
  It can use everything that the object holds. The reply may contain method definitions
  only. It is compiled without access to primitives, and is tried on a copy of the object,
  inside a transaction whose messages are not delivered if it fails. These are checks for
  correctness, and examples do not prove the absence of a harmful effect. Give such an
  agent only what it may misuse. Each synthesised method can be listed and read, with its
  origin and status.
- **Code as action** (`coding = true`) runs in a fresh vat that holds the tools and nothing
  else, under limits on fuel, memory and calls.
- **Tools** are methods with a description, which you chose. `traits gate` has a person
  approve what should not happen unasked.
- A model is shown the structure of an object and the kinds of arguments, never the contents
  of its slots. What a tool answers it does see, unless the tool keeps the result and hands
  out a handle.

Keys for model endpoints stay out of the environment. A program knows the name of an
environment variable, and the shell that runs `curl` reads its value, so a key is in no
image, no journal and no request that is shown.

## Between machines

An address is `skep://KEY@HOST:PORT/SECRET`. The handshake is Noise NK
(`Noise_NK_25519_ChaChaPoly_BLAKE2b`, over Monocypher): the door is authenticated by its
public key, each link has fresh keys, and everything after the handshake is encrypted,
authenticated and in order. The secret is 128 bits from the machine's random source, and is
sent only to a door that proved its key.

- **Holding an address is the permission.** There is no other login. Pass it on as you would a
  password, and end it with `door withdraw: address`. That stops new links. Those who hold
  a reference keep it until the link ends.
- **The caller is anonymous.** A door does not learn who opened an address. To tell callers
  apart, publish an object for each.
- `listenOn:` binds the loopback interface. Use `listenOn:host:` to be reachable from others.

## What is not covered

- **Code within one vat.** Nothing protects an object from the code of its own vat.
- **Methods that give too much away.** One that answers an inner object grants the use of its
  methods, and the VM cannot know that this was not meant.
- **Side channels.** The timing of answers can be measured, and how much memory is left.
- **Exhaustion.** Vats have no limits until you set them, and the number of vats that a package
  can start has none. Nor is there a limit on how many messages a peer may send.
- **The owner's doors.** The prompt, the editor and a served environment give access to
  everything, files and commands of the machine included. They are not for guests, and not for
  a network.
- **Images.** Load only an image that you made. It holds compiled code and whatever state the
  environment had, in the clear.

## Writing an object that others will hold

```
account := (|
    parent* = traits object.
    _balance := 0.
    _log := {}.
    balance = ( ^ _balance ).
    withdraw: n = ? 'Take n out, and answer what is left' (
        (n isInteger and: [ n > 0 and: [ n <= _balance ] ]) ifFalse: [
            ^ self error: 'cannot withdraw that' kind: #argument ].
        _balance := _balance - n.
        self _note: n.
        ^ _balance ).
    _note: n = ( _log := { n } ).
|).
```

Keep state in slots, write a method for each thing others may do, check arguments there, give
helpers a leading `_`, and answer values. To grant less than the whole object, make another
with fewer methods that holds the first, and give that away:

```
reader := (| _account = account. balance = ( ^ _account balance ) |).
```

## Reporting a hole

Open an issue at <https://github.com/germanviscuso/skep/issues>, with the shortest session
that shows it.
