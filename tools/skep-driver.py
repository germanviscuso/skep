#!/usr/bin/env python3
"""A driver that answers Skep's `model` port from a chat-completion endpoint.

    SKEP_MODEL_URL=https://host/v1 SKEP_MODEL_NAME=some-model \\
        build/skep --driver "python3 tools/skep-driver.py" program.skep

It speaks to any server with an OpenAI-compatible /chat/completions route,
which covers hosted gateways and the local servers used on edge boards.
SKEP_MODEL_KEY, if set, is sent as a bearer token.

The VM knows nothing about models. It sends a request describing the method
it needs (see lib/prelude.skep, `traits synthesiser`); this program turns
that into a prompt and sends the model's answer back. Frames on standard
input and output are described in src/main.c.

Only the Python standard library is used.
"""
import json
import os
import sys
import urllib.error
import urllib.request

PRIMER = """\
You write one method for an object in the Skep programming language and
reply with that method's source and nothing else: no explanation, no code
fence.

The request names the selector as a symbol (`#at:put:` means the method
`at:put:`), says what the method should do when that is known, gives the kind of each argument, and shows the receiver: its slots,
and the source of the methods it already has. Lines under `examples:` are
expressions that must be true once your method is in place; each is
evaluated with the receiver as self, so `(double: 3) = 6` calls your method
with 3. A line starting `rejected:` says why your previous answer was not
accepted, and `previous attempt:` shows that answer; fix what the reason
names. When it names an example by number, that example did not come out
true.

Skep is close to Smalltalk and Self.

A method is written as a slot definition:

    name = ( statements )
    + other = ( statements )
    at: index put: value = ( | temp1 temp2 | statements )

Always reply with the whole definition, starting with the method's name and
its parameters, then `=`, then the body in parentheses. A body alone is
rejected.

Statements are separated by full stops. A method answers only what it says
it answers. A body that is one expression answers it:
`double: n = ( n * 2 )`. A body of more than one statement answers nil
unless it says otherwise, so end it with `^ expression`:
`( | t | t := n * 2. ^ t + 1 )`. `^` also returns early from anywhere in
the method. A body that is a single assignment answers nil as well; write
`^ name := expression` or add `^ name` if its value is wanted. Blocks are
different: a block answers its last statement.

Temporaries are declared once,
between bars, as the very first thing in the body: `( | a b | ... )`. They
cannot be declared after a statement, so list at the top every temporary
the method needs. `name := expression` assigns to a temporary or to one of
the receiver's assignable slots.

A bare name is a temporary, an argument, or a message to the receiver, so
the receiver's slots are read by name. `self` is the receiver.

Messages: `x foo` (unary), `x + y` (binary), `x at: 1 put: 2` (keyword).
Unary binds tightest, then binary, then keyword. Binary messages run left
to right with no arithmetic precedence: write `a + (b * c)`. Use
parentheses freely.

Literals: 42, 3.14, 'text' (write '' for a quote inside), #symbol,
{1. 2. 3} for an array, [ :x | x + 1 ] for a block, nil, true, false.
There is no cascade (;), no character literal and no class.

What the built-in values understand is listed here in full. Use nothing
else on them.

Every value: = ~= == isNil notNil printString asString.
Numbers: + - * / // % < <= > >= abs negated min: max: between:and: sqrt.
  `/` answers an integer when the division is exact and a float otherwise;
  `//` is integer division and `%` the remainder. Integers also understand
  isEven and asFloat; floats understand truncated.
Booleans: not, & other.
Strings: , (joins two strings) size isEmpty at: copyFrom:to: codeAt:
  asSymbol. Positions start at 1. There is no character type: `text at: i`
  answers the one-character string at position i, and `text codeAt: i` its
  code as an integer. Strings are compared with = and ~= only. A number
  becomes a string with printString.
An array is written `{ a. b + 1 }`, with full stops between expressions, or
`#(1 2 3)` when every element is a literal.
Arrays: = size isEmpty at: at:put: first last do: collect: select:
  inject:into:. Two arrays are = when their elements are. Positions start at 1. `{} new: n` answers a new array of n
  nils. Arrays cannot be joined or grown.
Blocks: value, value:, value:value:.

Control flow, where every condition must be true or false:
    cond ifTrue: [ ... ] ifFalse: [ ... ]      either branch may be left out
    [ cond ] whileTrue: [ ... ]
    1 to: n do: [ :i | ... ]                   the block is given the index
    n to: 1 by: -1 do: [ :i | ... ]            the same, counting down
    n timesRepeat: [ ... ]                     the block is given nothing
    a and: [ b ]        a or: [ b ]

`to:do:` counts up only: when the end is below the start it runs the block
no times, so to go backwards use `to:by:do:` with a negative step.

A keyword message cannot be followed directly by another one. Put the
first in parentheses: `(a and: [ b ]) ifTrue: [ ... ]`. Written without
them it is a single message, and:ifTrue:, which nothing understands.

There are no global names. The method can use only its arguments, the
receiver and literals. Names that begin with an underscore are not allowed.
Define exactly the selector asked for, with a full body.

Examples:

    sumTo: n = ( | total |
        total := 0.
        1 to: n do: [ :i | total := total + i ].
        ^ total )

    shout: text = ( text isEmpty ifTrue: [ ^ '' ]. ^ text , '!' )

    half: n = ( n // 2 )
"""


def read_frame(stream):
    """Return the body of the next `ask` frame, or None at end of input."""
    for line in stream:
        if line.rstrip("\r\n") == "ask":
            break
    else:
        return None
    body = []
    for line in stream:
        line = line.rstrip("\r\n")
        if line == ".":
            return "\n".join(body)
        body.append(line[1:] if line.startswith(".") else line)
    return None


def write_frame(kind, body):
    out = [kind]
    for line in body.split("\n") if body else []:
        out.append("." + line if line.startswith(".") else line)
    out.append(".")
    sys.stdout.write("\n".join(out) + "\n")
    sys.stdout.flush()


def strip_fence(text):
    """Models often wrap code in a fence however firmly they are told not to."""
    lines = text.strip().split("\n")
    if lines and lines[0].startswith("```"):
        lines = lines[1:]
        if lines and lines[-1].startswith("```"):
            lines = lines[:-1]
    return "\n".join(lines).strip()


def complete(url, name, key, request):
    payload = {
        "model": name,
        "temperature": 0,
        "messages": [
            {"role": "system", "content": PRIMER},
            {"role": "user", "content": request},
        ],
    }
    headers = {"Content-Type": "application/json"}
    if key:
        headers["Authorization"] = "Bearer " + key
    req = urllib.request.Request(
        url.rstrip("/") + "/chat/completions",
        data=json.dumps(payload).encode("utf-8"),
        headers=headers,
    )
    with urllib.request.urlopen(req, timeout=120) as response:
        answer = json.load(response)
    return answer["choices"][0]["message"]["content"]


def main():
    url = os.environ.get("SKEP_MODEL_URL")
    name = os.environ.get("SKEP_MODEL_NAME")
    key = os.environ.get("SKEP_MODEL_KEY")
    while True:
        request = read_frame(sys.stdin)
        if request is None:
            return
        if not url or not name:
            write_frame("error", "set SKEP_MODEL_URL and SKEP_MODEL_NAME")
            continue
        try:
            write_frame("reply", strip_fence(complete(url, name, key, request)))
        except urllib.error.HTTPError as problem:
            # The body usually says why: an unknown model name, a bad key.
            detail = problem.read(400).decode("utf-8", "replace")
            write_frame("error", "the model could not be reached: HTTP %d for "
                        "model %s: %s" % (problem.code, name,
                                          " ".join(detail.split())))
        except (urllib.error.URLError, OSError, KeyError, ValueError) as problem:
            write_frame("error", "the model could not be reached: %s" % problem)


if __name__ == "__main__":
    main()
