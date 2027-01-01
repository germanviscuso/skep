# Things to try

Short sessions, one for each thing Skep can do, to be typed or pasted at the
prompt. Each begins with a new prompt unless it says otherwise:

```sh
build/skep
```

A whole block can be pasted: each statement in it ends with a full stop, and
beneath it is what the prompt answers, a line for each. `exit` or Ctrl-D leaves.
`make test` runs the sessions of this page, so what is shown is what you get.

How it all works is in [LANGUAGE.md](LANGUAGE.md); each stop says where.
To see it in one program with a front end, run the
[benchmark demo](../demos/README.md).

1. [Messages](#1-messages)
2. [An object](#2-an-object)
3. [An object made from another](#3-an-object-made-from-another)
4. [An error, mended where it happened](#4-an-error-mended-where-it-happened)
5. [Looking into things](#5-looking-into-things)
6. [Objects that run on their own](#6-objects-that-run-on-their-own)
7. [Limits, and who hears of a failure](#7-limits-and-who-hears-of-a-failure)
8. [A change tried out, and undone](#8-a-change-tried-out-and-undone)
9. [A method with a reason and examples](#9-a-method-with-a-reason-and-examples)
10. [Saved, and gone on from tomorrow](#10-saved-and-gone-on-from-tomorrow)
11. [A session played again](#11-a-session-played-again)
12. [Packages, and source written out](#12-packages-and-source-written-out)
13. [Tests, a parser, search, JSON](#13-tests-a-parser-search-json)
14. [A web server and a client](#14-a-web-server-and-a-client)
15. [Agents and models](#15-agents-and-models)
16. [Two environments that talk](#16-two-environments-that-talk)
17. [An environment that stays up](#17-an-environment-that-stays-up)
18. [The editor](#18-the-editor)
19. [A front end of your own](#19-a-front-end-of-your-own)
20. [Several threads](#20-several-threads)

## 1. Messages

Everything is an object, and everything done is a message (sections 2 to 4).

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

A block is an object too, and `ifTrue:` is a message with two of them:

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

## 2. An object

There are no classes. An object is written down with its slots and is there
(sections 5 and 6).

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

Add something to it while it is there, or give a method another text:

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

What is built in can be given methods in the same way:

```smalltalk
traits integer addSlot: double = ( self * 2 ).
21 double.
```

```
(| parent*. isInteger. //. %. \\. asFloat. asCharacter. asByte. isEven. printString. to:do:. to:by:do:. timesRepeat:. asLimbs. bitAnd:. bitOr:. bitXor:. bitNot. bitShift:. bitAt:. bitLength. printBase:. hash. even. odd. asInteger. truncated. asBytes:. double |)
42
```

## 3. An object made from another

A clone has slots of its own. A parent is asked what an object does not know
itself (section 7).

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

## 4. An error, mended where it happened

An error at the prompt stops, and keeps, what was running. Say what was
missing, and have it go on from there (sections 10 and 11).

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

`debug` is the turn that stopped. Its methods, and what they hold:

```smalltalk
debug stack.
debug context tempNamed: #price.
```

```
{add:. <top>}
100
```

Now write the method that is missing, and retry:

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

`debug step`, `debug stepOver`, `debug stepOut` and `debug proceed: aValue` are
the other ways on, and `self halt` in a method stops there on purpose.

## 5. Looking into things

A mirror shows what an object is made of, down to its bytecodes (sections 8
and 19).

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

The compiler, the prompt and the debugger are objects like these. This is the
text of a method of the list that is built in:

```smalltalk
(traits mirror on: traits list) sourceOf: #addFirst:.
```

```
'addFirst: thing = ( self add: thing at: 1 )'
```

## 6. Objects that run on their own

A vat has a heap of its own and does one thing at a time. What is in it is asked
with `<-`, which does not wait: it answers a promise (section 12).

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

A message can be sent to what is not there yet, and an error comes the same way
as an answer:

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

## 7. Limits, and who hears of a failure

A turn that never ends is ended, and the vat goes on (section 12).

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

An error that nobody asked about goes to the supervisor:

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

## 8. A change tried out, and undone

`attempt:` runs something, and puts everything back if what has to hold
afterwards does not. What was to be sent to others is not sent then either
(section 12).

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

Or try it on a copy of the whole vat:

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

## 9. A method with a reason and examples

A method can say why it is there and what has to be true of it. That is how one
that a model wrote is judged, before it is let in (section 13).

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

Write it wrong, and the example says so:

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

## 10. Saved, and gone on from tomorrow

The whole environment goes into one file, with what was under way in it
(section 15).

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

`false` says that this is the one that was saved. Leave it with `exit`, and go
on in another process:

```sh
build/skep --load work.image
```

`counter bump` answers 2 there, and the arrow keys have what you had typed.

## 11. A session played again

Keep a journal, and everything can be done again to the same bytes: what came
from outside, such as the time, is taken from the journal (section 15).

```sh
build/skep --journal day.journal -e 'started := clock now. plan := { 3. 1. 2 } sorted'
build/skep --show-journal day.journal
build/skep --rerun day.journal -e 'started printLine. plan'
```

The last one shows the time of the first.

## 12. Packages, and source written out

A package is a folder of source. An environment loads it, and what you change
in it while it runs is saved into the files, where they say it (section 20).
Work on a copy, since this changes it:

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

`p revert` undoes what was not saved, and `p reload` takes in files that were
edited elsewhere. An object by itself is written to a file with *file out*, and
run again with *file in*, as in Smalltalk:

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

## 13. Tests, a parser, search, JSON

Libraries are written in Skep and looked into like anything else (sections 14
and 18).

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

A parser is made of small ones, each of which can be tried alone:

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

Texts found by their words, JSON, and dates:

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

## 14. A web server and a client

A site has paths, and a vat for each connection (section 18). `http` is the
client; here it asks the site that is beside it.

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

An agent is an object with a model. What it may do is what it was handed, and
its own methods that say what they are for are its tools (section 13). Without a
model, this is a recording of one writing a method that was missing, and of its
being judged by its examples:

```sh
build/skep --replay tests/synthesis.replies --show-requests tests/synthesis.skep
```

(What is asked for is shown too. The error at the beginning belongs there: one
method was asked for three times and never came out right, so it was not taken.)

With a key for [OpenRouter](https://openrouter.ai), which costs a fraction of a
cent. The key stays in the shell, and is never in the environment:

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

`isLow` has no body: the model is asked to write it when it is first called, and
what it writes is taken only if the example holds. What is there from then on is
a method like any other.

Agents of a crew work side by side, each in a vat of its own: see section 13,
and the [benchmark demo](../demos/README.md), which is one.

## 16. Two environments that talk

What an object is to a program in another process, or on another machine, is a
reference like any other. The address is a secret: who has it has the object.
Everything between them is encrypted (section 15).

In one terminal:

```smalltalk
shop := (|
    stock := 7.
    sell: n = ( stock := stock - n. ^ stock ).
|).
door := links listenOn: 7001.
door publish: shop.
```

It answers an address, `skep://...@127.0.0.1:7001/...`. In another terminal, with
that address in place of `ADDRESS`:

```smalltalk
shop := nil.
(links open: 'ADDRESS') whenResolved: [ :it | shop := it ].
shop <- sell: 3.
```

`shop stock` is 4 in the first.

## 17. An environment that stays up

It serves whoever asks at a path, and goes on when they have left (section 15):

```sh
build/skep --serve /tmp/hive &
build/skep --ask /tmp/hive -e 'shop := (| stock := 5. sell: n = ( stock := stock - n. ^ stock ) |).'
build/skep --ask /tmp/hive -e 'shop sell: 2'
build/skep --ask /tmp/hive
build/skep --ask /tmp/hive --stop
```

The one without `-e` is a prompt there. A coding assistant that speaks MCP can be
given the same environment, with one tool, `eval`:

```sh
claude mcp add skep -- "$PWD/build/skep" "$PWD/tools/mcp.skep" /tmp/hive
```

## 18. The editor

Everything above can be seen and changed in a browser (section 19). In the
folder of step 12, or any other, enter this and then `editor open`:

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

## 19. A front end of your own

An object says what there is to see of it and what can be written and pressed,
and has a place in the editor. That is data, so there is no HTML (section 19,
"Front ends"). Enter this, then write `a` in the field and press Enter:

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

It is in a vat of its own. Send it something from the prompt and the page shows
it at once: `fruit root <- take: 'pear'`. *On its own*, in its corner, opens it
without the rest of the editor.

## 20. Several threads

Vats can run on as many threads as you say, and a run on several can be played
again from its journal like any other (section 12, "On several threads"):

```sh
build/skep --threads 4 --journal race.journal tests/journal/race/race.skep
build/skep --rerun race.journal -e ''
```

Both print the same, and another run on four threads may not.
