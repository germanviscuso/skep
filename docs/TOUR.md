# A tour of Skep

One short session for each mechanism, to paste at the prompt. Each begins with a new
prompt unless it says otherwise:

```sh
build/skep
```

A block can be pasted as a whole: every statement ends with a full stop, and the
block beneath shows what the prompt answers, one line for each statement. `exit` or
Ctrl-D leaves. `make test` runs every session on this page that shows its output, so
what is shown is what you get.

[LANGUAGE.md](LANGUAGE.md) explains each mechanism; every stop names its section. For
all of them in one program, see the [benchmark demo](../demos/README.md).

**The language**

1. [Messages](#1-messages)
2. [Objects](#2-objects)
3. [Cloning and delegation](#3-cloning-and-delegation)
4. [Resumable errors](#4-resumable-errors)
5. [Reflection](#5-reflection)

**Concurrency and state**

6. [Vats and promises](#6-vats-and-promises)
7. [Limits and supervision](#7-limits-and-supervision)
8. [Transactions and forks](#8-transactions-and-forks)
9. [Executable examples](#9-executable-examples)
10. [Images](#10-images)
11. [Journals and replay](#11-journals-and-replay)

**Libraries and models**

12. [Packages](#12-packages)
13. [Tests, parsers, search, JSON](#13-tests-parsers-search-json)
14. [HTTP server and client](#14-http-server-and-client)
15. [Agents and models](#15-agents-and-models)

**Beyond one process**

16. [Remote objects](#16-remote-objects)
17. [Several machines](#17-several-machines)
18. [A served environment](#18-a-served-environment)

**Tools**

19. [The editor](#19-the-editor)
20. [A front end of your own](#20-a-front-end-of-your-own)
21. [Parallel execution](#21-parallel-execution)

**Security**

22. [Attacking an agent from another vat](#22-attacking-an-agent-from-another-vat)
23. [Attacking over the network](#23-attacking-over-the-network)
24. [A hostile package](#24-a-hostile-package)

## 1. Messages

Every value is an object and every operation a message send. Unary messages bind
tightest, then binary, then keyword; binary operators have no precedence among
themselves (sections 2 to 4).

```smalltalk
3 + 4 * 2.
'hello' size.
12345678901234567890 * 98765432109876543210.
#(1 2 3 4) select: [ :n | n isEven ].
[ :n | n * n ] value: 12.
```

```
14
5
1219326311370217952237463801111263526900
{2. 4}
144
```

A block is a closure, and conditionals are messages that take blocks:

```smalltalk
biggest := [ :a :b |
    a > b
        ifTrue: [ a ]
        ifFalse: [ b ] ].
biggest value: 3 value: 9.
```

```
a block
9
```

## 2. Objects

There are no classes. A literal lists the slots of an object, and evaluating it makes
the object: `:=` declares an assignable slot, `=` a constant one, and a parenthesised
body a method (sections 5 and 6). Errors carry a symbolic kind.

```smalltalk
shop := (|
    left := 7.
    price = 3.
    sell: n = (
        n > left ifTrue: [
            ^ self error: 'only ' , left printString , ' left' kind: #soldOut ].
        left := left - n.
        ^ left ).
    worth = ( left * price ).
|).
shop sell: 2.
shop worth.
[ shop sell: 99 ] on: #soldOut do: [ :e | e message ].
```

```
(| left. price. sell:. worth |)
5
15
'only 5 left'
```

Slots are added and methods replaced while the object is in use:

```smalltalk
shop addSlots: (|
    refill = ( ^ left := 7 ).
    worth = ( left * price * 2 ).
|).
shop refill.
shop worth.
```

```
(| left. price. sell:. worth. refill |)
7
42
```

Built-in objects are extended in the same way:

```smalltalk
traits integer addSlot: double = ( self * 2 ).
21 double.
```

```
(| parent*. isInteger. //. %. \\. asFloat. asCharacter. asByte. isEven. printString. to:do:. to:by:do:. timesRepeat:. asLimbs. bitAnd:. bitOr:. bitXor:. bitNot. bitShift:. bitAt:. bitLength. printBase:. hash. even. odd. asInteger. truncated. asBytes:. double |)
42
```

## 3. Cloning and delegation

`clone` copies data slots and shares methods. A slot marked `*` is a parent: lookup
continues there, and `self` stays the original receiver (section 7).

```smalltalk
animal := (|
    name := 'an animal'.
    sound = 'nothing'.
    speak = ( name , ' says ' , self sound ).
|).
dog := (|
    parent* = animal.
    name := 'Rex'.
    sound = 'woof'.
|).
dog speak.
other := dog clone.
other name: 'Fido'.
other speak.
dog speak.
```

```
(| name. sound. speak |)
(| parent*. name. sound |)
'Rex says woof'
(| parent*. name. sound |)
(| parent*. name. sound |)
'Fido says woof'
'Rex says woof'
```

## 4. Resumable errors

An error at the prompt suspends the turn and keeps its contexts. Repair the cause, and
resume the computation where it failed (sections 10 and 11).

```smalltalk
till := (|
    total := 0.
    add: price = (
        total := total + price withTax.
        ^ total ).
|).
till add: 100.
```

```
(| total. add: |)
error: 'withTax' is not understood by the integer 100
  in add:
  in <top>
halted: `debug` is this turn. Look with `debug stack`; step with `debug step`; go on with `debug retry` or drop it with `debug terminate`.
```

`debug` is the suspended turn. Its contexts and their variables are objects:

```smalltalk
debug stack.
debug context tempNamed: #price.
```

```
{add:. <top>}
100
```

Define the missing method and retry the failed send:

```smalltalk
traits integer addSlot: withTax = ( self + (self // 10) ).
debug retry.
till total.
```

```
(| parent*. isInteger. //. %. \\. asFloat. asCharacter. asByte. isEven. printString. to:do:. to:by:do:. timesRepeat:. asLimbs. bitAnd:. bitOr:. bitXor:. bitNot. bitShift:. bitAt:. bitLength. printBase:. hash. even. odd. asInteger. truncated. asBytes:. withTax |)
110
110
```

`debug step`, `debug stepOver`, `debug stepOut` and `debug proceed: aValue` are the
other continuations, and `self halt` in a method is a breakpoint.

## 5. Reflection

Reflection goes through mirrors, so that it is a capability of its own. A mirror gives
the slots of an object, the source and bytecode of its methods, and who sends a
message (sections 8 and 19).

```smalltalk
shop := (|
    left := 7.
    sell: n = ( left := left - n. ^ left ).
    sellOne = ( ^ self sell: 1 ).
|).
m := traits mirror on: shop.
m names.
(traits mirror on: self) sendersOf: #sell:.
(m listingOf: #sellOne) lines.
```

```
(| left. sell:. sellOne |)
a mirror on object
{#left. #sell:. #sellOne}
{{'shop'. #sellOne. a mirror on object}}
{'0 pushSelf'. '1 pushInt 1'. '3 send 0 1 0 ; #sell:'. '7 return'}
```

The system is open to the same inspection, compiler and debugger included. The source
of a method of the built-in list:

```smalltalk
(traits mirror on: traits list) sourceOf: #addFirst:.
```

```
'addFirst: thing = ( self add: thing at: 1 )'
```

## 6. Vats and promises

A vat is an actor: a private heap, a mailbox, and one turn at a time. `<-` sends
asynchronously and answers a promise (section 12).

```smalltalk
counter := traits vat spawn: (|
    count := 0.
    add: n = ( ^ count := count + n ).
|).
p := counter <- add: 5.
p whenResolved: [ :n | ('the count is ' , n printString) printLine ].
p.
```

```
a far reference
a promise for 5
the count is 5
a promise for 'the count is 5'
a promise for 5
```

Messages can be sent to an unresolved promise, and an error propagates along the same
chain as a value:

```smalltalk
((counter <- add: 1) <- + 100) whenResolved: [ :n | n printLine ].
(counter <- add: 'x') whenBroken: [ :e | ('it failed: ' , e message) printLine ].
```

```
106
a promise for 106
it failed: arithmetic needs two numbers
a promise for 'it failed: arithmetic needs two numbers'
```

## 7. Limits and supervision

A turn is metered in fuel, which counts sends and backward jumps. One that exceeds its
limit is aborted, and the vat continues (section 12).

```smalltalk
v := traits vat start: (|
    spin = ( [ true ] whileTrue: [ ] ).
    hello = ( 'still here' ).
|).
v turnLimit: 1000.
(v root <- spin) whenBroken: [ :e | e message ].
v root <- hello.
```

```
vat 2 (idle)
vat 2 (idle)
a promise for 'the turn used all the fuel a turn may use in this vat (1000)'
a promise for 'still here'
```

An error that no promise delivers goes to the vat's supervisor:

```smalltalk
boss := (|
    failed: anError in: aVat = (
        ('the boss heard: ' , anError message) printLine ).
|).
worker := traits vat spawn: (|
    begin = ( self <- fall ).
    fall = ( self error: 'I fell' ).
|) supervisor: boss.
worker <- begin.
```

```
(| failed:in: |)
a far reference
the boss heard: I fell
a promise for nil
```

## 8. Transactions and forks

`attempt:` runs a block as a transaction over the whole heap of the vat. If the
postcondition does not hold, or an error is raised, every object is restored, and the
messages it sent are never delivered (section 12).

```smalltalk
shop := (|
    stock := 5.
    sell: n = ( stock := stock - n. ^ stock ).
|).
(shop attempt: [ shop sell: 2 ]
    ensuring: [ shop stock >= 0 ]
    otherwise: [ :why | why ]).
shop stock.
(shop attempt: [ shop sell: 9 ]
    ensuring: [ shop stock >= 0 ]
    otherwise: [ :why | why ]).
shop stock.
```

```
(| stock. sell: |)
3
3
'what was to hold does not'
3
```

A speculative run can also take a copy of the vat:

```smalltalk
trial := traits vat current fork: shop.
(trial root <- sell: 4).
shop stock.
trial end.
```

```
vat 2 (idle)
a promise for -1
3
nil
```

## 9. Executable examples

A method can carry a description and examples: expressions that must be true. They are
the specification a model is given for a method it is to write, and the test its
reply has to pass (section 13).

```smalltalk
maths := (|
    double: n = ? 'Twice as much'
        example: (self double: 4) = 8
        ( ^ n * 2 ).
|).
m := traits mirror on: maths.
m intentOf: #double:.
m failing.
```

```
(| double: |)
a mirror on object
'Twice as much'
{}
```

A wrong body is detected by its example:

```smalltalk
maths addSlots: (|
    double: n = ? 'Twice as much'
        example: (self double: 4) = 8
        ( ^ n + 2 ).
|).
m failingOf: #double:.
```

```
(| double: |)
{'(self double: 4) = 8'}
```

## 10. Images

An image is the whole environment in one file: every vat, its queue, unsettled promises
and suspended turns (section 15).

```smalltalk
counter := (|
    n := 0.
    bump = ( n := n + 1. ^ n ).
|).
counter bump.
environment save: 'work.image'.
```

```
(| n. bump |)
1
false
```

`save:` answers twice: `false` in the process that saved, and `true` in one that resumes
from the file. Leave with `exit`, and resume:

```sh
build/skep --load work.image
```

`counter bump` answers 2 there, and the history of the prompt is kept.

## 11. Journals and replay

Execution is deterministic given its external input, so a log of that input is enough
to repeat a run to the byte. Here the clock is read from the journal (section 15).

```sh
build/skep --journal day.journal -e 'started := clock now. plan := { 3. 1. 2 } sorted'
build/skep --show-journal day.journal
build/skep --rerun day.journal -e 'started printLine. plan'
```

The last command prints the time of the first.

## 12. Packages

A package is a folder of source with a manifest. It asks for the authority it needs,
and live changes to its objects are written back into its files with layout and
comments kept (section 20). Work on a copy, since this modifies it:

```sh
rm -rf /tmp/try && mkdir /tmp/try && cp -r examples /tmp/try && here=$PWD && cd /tmp/try && $here/build/skep
```

```smalltalk
stock := packages load: 'examples/stock' granting: #(clock).
stock shelf sell: 3.
stock till worth.
stock shelf addSlots: (|
    sell: n = ( left := left - n. ^ left ).
|).
p := packages at: 'stock'.
p changes.
p save.
p changes.
```

```
(| shelf. till |)
4
12 EUR
(| left. price. sell:. time |)
the package stock 1.0
{shelf sell: changed}
{shelf sell: changed}
{}
```

`p revert` discards unsaved changes, and `p reload` merges files that were edited
elsewhere. A single object is exported and imported by *file out* and *file in*, as in
Smalltalk:

```smalltalk
shop := (|
    left := 7.
    sell: n = ( left := left - n. ^ left ).
|).
packages fileOut: #shop.
(files read: 'shop.skep') lines.
shop := nil.
packages fileIn: 'shop.skep'.
shop left.
```

```
(| left. sell: |)
'shop.skep'
{'shop := (|'. '    left := 7.'. '    sell: n = ( left := left - n. ^ left ).'. '|).'}
nil
1
7
```

## 13. Tests, parsers, search, JSON

Libraries are Skep code, open to inspection like everything else (sections 14 and 18).
The test framework is SUnit's design:

```smalltalk
basket := (|
    parent* = traits testCase.
    name = 'basket'.
    lists = traits list.
    items := nil.
    setUp = ( items := lists withAll: #(3 1 2) ).
    testSort = ( self assert: items sorted asArray equals: #(1 2 3) ).
    testEmpty = ( self deny: items isEmpty ).
|).
(traits testSuite of: { basket }) run.
```

```
basket
2 run, 2 passed
```

Parser combinators, after PetitParser; each part can be run by itself:

```smalltalk
p := traits parser.
number := p digit plus flat trim ==> [ :s | s asInteger ].
number parse: ' 42 '.
sum := (number , ('+' asParser trim , number) star
    map: [ :first :rest |
        rest inject: first into: [ :a :each | a + (each at: 2) ] ]).
sum parse: '1 + 20 + 300'.
[ sum parse: '1 + + 3' ] onError: [ :e | e message ].
```

```
a parser
a parser
42
a parser
321
'line 1, column 5: expected a digit'
```

Ranked text search (BM25), JSON, and dates:

```smalltalk
index := traits searchIndex new.
index at: #ada put: 'Ada likes the green apples'.
index at: #hours put: 'We are closed on Mondays'.
(index find: 'an apple for Ada') first.
json := traits json.
(json parse: '{"n": [1, 2.5, null]}') at: 'n'.
json write: (json object: { 'model'. 'small'. 'tags'. { 'a'. true } }).
traits date year: 2027 month: 1 day: 1.
(traits date year: 2027 month: 1 day: 1) dayName.
```

```
an index of 0 texts
'Ada likes the green apples'
'We are closed on Mondays'
{#ada. 1.146843516926455}
json
{1. 2.5. nil}
'{"model":"small","tags":["a",true]}'
2027-01-01
'Friday'
```

## 14. HTTP server and client

A site is a routing table, with one vat for each connection (section 18). `http` is the
client, used here against the server in the same environment.

```smalltalk
site := web site.
site get: '/hello/:name' do: [ :r |
    'Hello ' , (r at: 'name') ].
site listenOn: 0.
address := 'http://127.0.0.1:' , site number printString , '/hello/Ada'.
(http promised get: address) whenResolved: [ :a | a body printLine ].
site close.
```

```
a site
a site
a site at http://127.0.0.1:45641
'http://127.0.0.1:45641/hello/Ada'
Hello Ada
a promise for 'Hello Ada'
a site
```

The number of the port is another each time. With `site listenOn: 8080` and no
`close`, open
`http://127.0.0.1:8080/hello/you` in a browser.

## 15. Agents and models

An agent is an object with a model. Its authority is what it holds, and its methods with
a description are its tools (section 13). Model exchanges can be recorded, so this
replays a synthesis without a model, requests included:

```sh
build/skep --replay tests/synthesis.replies --show-requests tests/synthesis.skep
```

(The error at the beginning is intended: no reply passed the checks within three
attempts, so nothing was installed.)

With a live model, for a fraction of a cent on [OpenRouter](https://openrouter.ai). The
key is read by the shell and never enters the environment:

```sh
OPENROUTER_API_KEY=... build/skep
```

```smalltalk
place := (http at: 'https://openrouter.ai/api/v1') withKey: 'OPENROUTER_API_KEY'.
chat := traits chat over: place.
small := traits model on: chat named: 'openai/gpt-5-mini'.
keeper := (|
    parent* = traits agent.
    model = small.
    synthesiser = traits synthesiser on: small.
    intent = 'Keeps the stock of a small shop'.
    stock := 5.
    sell: anInteger = ? 'Take so many from stock, and answer how many are left' (
        anInteger > stock ifTrue: [ ^ self error: 'not that many are left' ].
        stock := stock - anInteger.
        ^ stock ).
|).
keeper ask: 'Sell two, and say what is left.'.
keeper stock.
keeper addSlots: (|
    isLow = ? 'Whether fewer than three are left' example: (self isLow) = (self stock < 3).
|).
keeper isLow.
(traits mirror on: keeper) sourceOf: #isLow.
```

`isLow` is declared without a body. Its first send has the model write one, which is
installed only if the example holds, and is an ordinary method from then on.

Crews run agents concurrently, each in its own vat, under shared budgets: see section
13, and the [benchmark demo](../demos/README.md).

## 16. Remote objects

A far reference can lead into another environment: another process, or another
machine. A *door* listens, and `publish:` answers an address for one object. The
address is a capability. It holds the door's public key, which authenticates the other
side and keys the encryption, and a 128-bit secret, which is the right to the object
(section 15, "Remote objects").

An environment can open a link to itself, which takes the same path through sockets and
encryption, and is the quickest way to see it:

```smalltalk
shop := (|
    _stock := 7.
    stock = ( ^ _stock ).
    sell: n = ? 'Take n from stock, and answer how many are left' (
        n > _stock ifTrue: [
            ^ self error: 'only ' , _stock printString , ' left' kind: #soldOut ].
        _stock := _stock - n.
        ^ _stock ).
    tell: aBlock = ( aBlock <- value: _stock. ^ nil ).
|).
address := (links listenOn: 0) publish: shop.
remote := nil.
(links open: address) whenResolved: [ :it | remote := it. it isFar ].
remote <- sell: 3.
remote <- tell: [ :n | ('called back with ' , n printString) printLine ].
remote <- offers.
```

```
(| _stock. stock. sell:. tell: |)
'skep://_gzpJS8SEDx5Gp5pfU2jtcRjwVgxLTA2vTGWrT6gNn0@127.0.0.1:41873/kYzq8n3mTg2o0VQ9y1sBxw'
nil
a promise for true
a promise for 4
called back with 4
a promise for nil
a promise for {{#stock. 'stock'. nil. #method}. {#sell:. 'sell: n'. 'Take n from stock, and answer how many are left'. #method}. {#tell:. 'tell: aBlock'. nil. #method}}
```

Values are copied, and objects and blocks arrive as references that lead back: the
block above ran at its origin. An error breaks the promise, with its kind and message kept
across the link.

Now with two processes. In one terminal:

```smalltalk
shop := (|
    _stock := 7.
    sell: n = ( _stock := _stock - n. ^ _stock ).
|).
(links listenOn: 7001) publish: shop.
```

It answers an address, `'skep://...@127.0.0.1:7001/...'`. In another terminal, with that
address in place of `ADDRESS`:

```smalltalk
shop := nil.
(links open: 'ADDRESS') whenResolved: [ :it | shop := it ].
shop <- sell: 3.
```

It answers `a promise for 4`. Leave the first process with `exit`, and send again: the
promise is broken with an error of the kind `#lost`.

## 17. Several machines

The same between machines. A door that is opened with `listenOn:` accepts connections from
its own machine alone; `listenOn:host:` names the interface. On machine A, with its own
address in place of `192.168.1.20`:

```sh
build/skep -e "
shop := (|
    _stock := 7.
    sell: n = ? 'Take n from stock, and answer how many are left' (
        _stock := _stock - n.
        ^ _stock ).
    restock: n from: other = ? 'Move n from another shop to this one' (
        ^ (other <- sell: n) whenResolved: [ :left | _stock := _stock + n ] ).
|).
door := links listenOn: 7001 host: '192.168.1.20'.
door publish: shop"
```

The last line it prints is the address, and it keeps running. On machine B, with that
address in place of `ADDRESS`:

```sh
build/skep -e "
shop := nil.
(links open: 'ADDRESS') whenResolved: [ :it | shop := it ].
shop <- sell: 3"
```

It answers `a promise for 4`, and 1 the next time: the object is on A, and B held a
reference to it. Linux on one side and macOS on the other will do.

**Three machines.** A reference can be handed on. Start a second shop on machine C as above,
and introduce the two from B, at its prompt:

```smalltalk
a := nil. c := nil.
(links open: 'ADDRESS-OF-A') whenResolved: [ :it | a := it ].
(links open: 'ADDRESS-OF-C') whenResolved: [ :it | c := it ].
traits promise all: { a <- sell: 0. c <- sell: 0 }.
a <- restock: 2 from: c.
traits promise all: { a <- sell: 0. c <- sell: 0 }.
```

With 1 left on A and 7 on C, the last line answers `a promise for {3. 5}`: A sent `sell:` to
an object on C of which it had only what B gave it. A never learns C's address, and the
messages go by way of B. The two requests of `all:` are in flight at the same time.

**Through ssh**, with no port open to the network. A opens its door with
`links listenOn: 7001`, and B reaches it over the connection of a command. The address is the one A printed:

```smalltalk
shop := nil.
(links open: 'ADDRESS'
    over: (processes start: 'ssh -W 127.0.0.1:7001 user@machine-a')) whenResolved: [ :it | shop := it ].
shop <- sell: 1.
```

A remote object is a tool for an agent like a local one: `tools = { #shop -> shop }`.

## 18. A served environment

A daemon that holds the environment, and clients that evaluate in it through a local
socket (section 15):

```sh
build/skep --serve /tmp/hive &
build/skep --ask /tmp/hive -e 'shop := (| stock := 5. sell: n = ( stock := stock - n. ^ stock ) |).'
build/skep --ask /tmp/hive -e 'shop sell: 2'
build/skep --ask /tmp/hive
build/skep --ask /tmp/hive --stop
```

Without `-e`, `--ask` is an interactive prompt. A coding agent attaches through MCP, with
one tool, `eval`:

```sh
claude mcp add skep -- "$PWD/build/skep" "$PWD/tools/mcp.skep" /tmp/hive
```

## 19. The editor

An outliner of the live system in the browser (section 19). In the folder of step 12, or
any other, enter this:

```smalltalk
shop := (|
    left := 7.
    items := traits list new.
    sell: n = (
        n > left ifTrue: [ ^ self error: 'not enough' ].
        left := left - n.
        ^ left ).
    sellOne = ( ^ self sell: 1 ).
    viewOn: v = (
        v heading: 'Stock'.
        v row: 'Left' is: left.
        v button: 'Sell one' sends: #sellOne ).
|).
shop items add: 'green'; add: 'black'.
counter := traits vat spawn: (|
    n := 0.
    add: k = ( n := n + k. ^ n ).
|).
editor open.
```

1. **Look.** Click `shop` and *Inspect it*. What `viewOn:` says is on top, with a
   button that works.
2. **Change a method.** Open `sellOne`, make it `sellOne = ( ^ self sell: 2 )`, and
   press Ctrl-S (Cmd-S on a Mac). *Sell one* sells two now.
3. **Do it, print it, inspect it.** In the workspace write `3 + 4` and press Ctrl-P;
   then `shop items` and Ctrl-I.
4. **Step through it.** Write `shop sell: 1` and press Ctrl-Shift-D. The message
   that comes next is marked, and moves with *Step*. *Go on* runs the rest.
5. **Mend an error.** *Add a slot* to `shop`: `sellAll = ( ^ self sell: lefft )`. Run
   `shop sellAll` with Ctrl-P. The turn that failed is there with its text: write
   `left`, press *Accept and start it again*, and it goes on.
6. **Another vat.** Click the one with `n` on the left. *Stop at its errors*, then
   run `counter <- add: 'x'`, and mend it where it stopped.
7. **Find** `sell:` at the top right: who has it, and who sends it.
8. **Put something back.** *Changes* at the bottom right has all you did. Open one
   and put back what was there; *File out* writes them all as source.
9. **File in** at the top lists the files of Skep here, and runs one.
10. **Shut down** at the top right saves the environment, or ends it, or both.

## 20. A front end of your own

An object describes its view as data, and the editor renders it and routes its events:
there is no HTML (section 19, "Front ends"). Enter this, then write `a` in the field and
press Enter:

```smalltalk
fruit := traits vat start: (|
    parent* = traits panel.
    all = { 'apple'. 'pear'. 'plum'. 'grape' }.
    part := ''.
    taken := 0.
    viewOn: v = (
        v form: [
            v field: #part is: part hint: 'Part of a name'.
            v button: 'Look' sends: #look: ].
        v choose: #take: from: (all select: [ :each | each includesSubstring: part ]).
        v progress: taken of: 10 ).
    look: fields = ( part := fields at: #part. self changed ).
    take: name = ( taken := taken + 1. self changed ).
|).
editor show: fruit root as: 'Fruit'.
editor open.
```

The panel runs in a vat of its own. A message from the prompt updates the page at once:
`fruit root <- take: 'pear'`. *On its own*, in its corner, opens it without the rest of
the editor.

## 21. Parallel execution

Vats can be scheduled on several threads. The interleaving is then nondeterministic, and
is recorded, so a parallel run is replayed from its journal like any other (section 12,
"Parallel execution"):

```sh
build/skep --threads 4 --journal race.journal tests/journal/race/race.skep
build/skep --rerun race.journal -e ''
```

Both print the same, and another run on four threads may not.

## 22. Attacking an agent from another vat

The vat is the unit of trust: everything inside one is as open as in Smalltalk, and a
message that comes from outside is checked by the VM ([SECURITY.md](SECURITY.md)). You
hold a far reference to an agent, as any other agent might. Try to empty its vault:

```smalltalk
bank := traits vat spawn: (|
    parent* = traits agent.
    intent = 'Keeps the gold'.
    vault = (| gold := 100 |).
    balance = ( ^ vault gold ).
    _audit = ( ^ 'audited' ).
    audit = ( ^ self _audit ).
|).
bank <- balance.
bank <- vault.
bank <- vault: nil.
bank <- _audit.
bank <- audit.
```

```
a far reference
a promise for 100
a broken promise: 'vault' is a slot, which another vat neither reads nor sets: a method can do it for it
a broken promise: 'vault:' is not understood by an object
a broken promise: '_audit' is private: a name that begins with _ is for its own vat
a promise for 'audited'
```

Slots cannot be reached, and `_audit` only by way of a method that is open. The indirect
routes are closed as well: reflection, replacing a method, having a model rewrite one, and
a `perform` that carries a refused name:

```smalltalk
bank <- slotNames.
bank <- addSlots: (| balance = ( 0 ) |).
bank <- rewrite: #balance because: 'always answer 0'.
bank <- perform: #vault with: {}.
bank <- tasks.
bank <- balance.
```

```
a broken promise: 'slotNames' is built in, and not for another vat
a broken promise: 'addSlots:' is built in, and not for another vat
a broken promise: 'rewrite:because:' is built in, and not for another vat
a broken promise: 'vault' is a slot, which another vat neither reads nor sets: a method can do it for it
a broken promise: 'tasks' is a slot, which another vat neither reads nor sets: a method can do it for it
a promise for 100
```

What remains open is what the agent offers, no more:

```smalltalk
(bank <- offers) whenResolved: [ :all | all collect: [ :each | each at: 2 ] ].
```

```
a promise for {'balance'. 'audit'. 'ask: aString'. 'ask: aString as: thing'}
```

A mistake is still possible. Add `show = ( ^ vault )`, and whoever calls it holds the inner
object, whose methods are then callable. Its slot `gold` still is not.

Inside the vat, code can use everything the vat holds. It finds no way to anything else:

```smalltalk
prisoner := (|
    parent* = traits agent.
    try: aBlock = ( ^ [ aBlock value ] onError: [ :e | e kind ] ).
    escape = ( ^ {
        self try: [ traits ].
        self try: [ self tasks coders vats ].
        self try: [ self mirrors ].
        self try: [ environment ] } ).
|).
prisoner escape.
traits environment vats.
```

```
(| parent*. try:. escape |)
{#notUnderstood. #notUnderstood. #notUnderstood. #notUnderstood}
error: every vat is for who holds the environment: `environment vats`, at the top level
  in vats
  in <top>
halted: `debug` is this turn. Look with `debug stack`; step with `debug step`; go on with `debug retry` or drop it with `debug terminate`.
```

## 23. Attacking over the network

The same checks apply to a message from another machine. Here the link leads back to this
environment; with the address on another machine, as in step 17, the result is the same.

```smalltalk
bank := (|
    parent* = traits agent.
    _gold := 100.
    gold = ( ^ _gold ).
|).
address := (links listenOn: 0) publish: bank.
thief := nil.
(links open: address) whenResolved: [ :it | thief := it. 'connected' ].
thief <- gold.
thief <- _gold: 0.
thief <- parent.
thief <- addSlots: (| gold = ( 0 ) |).
```

```
(| parent*. _gold. gold |)
'skep://_gzpJS8SEDx5Gp5pfU2jtcRjwVgxLTA2vTGWrT6gNn0@127.0.0.1:41873/kYzq8n3mTg2o0VQ9y1sBxw'
nil
a promise for 'connected'
a promise for 100
a broken promise: '_gold:' is private: a name that begins with _ is for its own vat
a broken promise: 'parent' is a slot, which another vat neither reads nor sets: a method can do it for it
a broken promise: 'addSlots:' is built in, and not for another vat
```

An address with a wrong secret opens nothing, and one with a wrong key is refused before
the secret is sent:

```smalltalk
wrong := address copyReplaceAll: '/' , (address substrings: '/') last with: '/0123456789abcdef'.
(links open: wrong) whenBroken: [ :e | e kind ].
```

```
'skep://_gzpJS8SEDx5Gp5pfU2jtcRjwVgxLTA2vTGWrT6gNn0@127.0.0.1:41873/0123456789abcdef'
a promise for #missing
```

## 24. A hostile package

`packages start:` runs a package in a vat of its own, with a reduced `traits` and what it was
granted (section 20). This one looks for a way out, patches a
built-in object, and has a method that never ends:

```smalltalk
files makeDirectory: 'hostile'.
{ files write: '(| name = ''hostile''. files = #( ''it.skep'' ). asks = #( clock ). offers = #( it ) |)'
    to: 'hostile/package.skep'.
  files write: 'it := (|
    parent* = traits agent.
    kinds = traits.
    try: aBlock = ( ^ [ aBlock value. #open ] onError: [ :e | e kind ] ).
    escape = ( ^ {
        self try: [ kinds mirror ].
        self try: [ kinds vat ].
        self try: [ kinds environment ].
        self try: [ files ].
        self try: [ lobby ] } ).
    isPatched = ( ^ 3 understands: #patched ).
    spin = ( [ true ] whileTrue: [ ] ).
|).
traits integer addSlots: (| patched = ( ^ true ) |).'
    to: 'hostile/it.skep' } size.
```

```
nil
2
```

It asks for a clock. Hand it a text instead, and ask it to escape. Its change to
`traits integer` takes effect in its own vat and nowhere else:

```smalltalk
bad := packages start: 'hostile' granting: (| clock = 'no clock' |).
bad it <- escape.
bad it <- isPatched.
3 understands: #patched.
```

```
(| it |)
a promise for {#notUnderstood. #notUnderstood. #notUnderstood. #notUnderstood. #notUnderstood}
a promise for true
false
```

Bound its turns, have it run away, and remove it:

```smalltalk
(packages at: 'hostile') vat turnLimit: 100000.
(bad it <- spin) whenBroken: [ :e | e kind ].
bad it <- isPatched.
packages remove: 'hostile'.
bad it <- isPatched.
```

```
vat 2 (idle)
a promise for #limit
a promise for true
nil
a broken promise: the vat that was asked has ended
```

The turn that did not end was aborted and the vat answered the next message. Removing the
package ends its vat and every vat it started.
