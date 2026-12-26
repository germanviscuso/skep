#!/usr/bin/env python3
"""Drive the REPL through a pseudo-terminal and check the line editor.

    tests/repl/keys.py path/to/skep

Types at the prompt the way a person would: text, arrow keys, Home, Delete,
Backspace, pastes as a terminal sends them, and `exit`. Prints nothing and exits 0 when every step behaves.
"""
import os
import pty
import re
import select
import sys
import time

UP, DOWN, RIGHT, LEFT = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
HOME, END, DELETE, BACKSPACE = "\x1b[H", "\x1b[F", "\x1b[3~", "\x7f"
PASTE, PASTED = "\x1b[200~", "\x1b[201~"


def main():
    binary = sys.argv[1]
    pid, fd = pty.fork()
    if pid == 0:
        os.environ["TERM"] = "xterm"
        os.execv(binary, [binary])
    seen = ""

    def read_until(pattern, what):
        nonlocal seen
        deadline = time.time() + 10
        while time.time() < deadline:
            match = re.search(pattern, seen)
            if match:
                seen = seen[match.end():]
                return
            ready, _, _ = select.select([fd], [], [], 0.2)
            if ready:
                try:
                    seen += os.read(fd, 4096).decode("utf-8", "replace")
                except OSError:
                    break
        sys.exit("repl: %s: did not see %r in %r" % (what, pattern, seen[-300:]))

    def keys(text):
        os.write(fd, text.encode())

    result = lambda n: r"\n%s\r\n" % n

    # The prompt is drawn once the terminal is ours to read key by key, so
    # nothing is typed before it shows, as a person would not. Keys sent
    # sooner would reach the terminal while it is still in line mode.
    def at_prompt():
        read_until(r"skep(\[\d+\])?> ", "a prompt")

    def enter(text, pattern, what):
        at_prompt()
        keys(text)
        read_until(pattern, what)

    enter("3 + 4\r", result(7), "a typed line")
    enter(UP + "\r", result(7), "up arrow brings the last line back")
    enter("2 + 5" + HOME + DELETE + "40\r", result(45),
          "Home, Delete and typing at the start")
    enter("100 + 26" + LEFT + BACKSPACE + "\r", result(106),
          "left arrow and Backspace inside the line")
    enter("1 + 1" + LEFT * 5 + RIGHT + "9" + END + "0\r", result(29),
          "moving both ways, then End")
    enter(UP + UP + UP + DOWN + "\r", result(106),
          "down arrow after going back three lines")
    enter("5 +" + UP + DOWN + " 6\r", result(11),
          "a half-typed line survives a look at history")
    enter("'año'" + LEFT + LEFT + BACKSPACE + "\r", r"\n'ao'\r\n",
          "Backspace removes a whole accented letter")
    enter("oops\x03", r"\^C\r\n", "Ctrl-C abandons the line")

    # An escape sequence cut short by Enter does not swallow the Enter.
    enter("20 + 2\x1b[\r", result(22), "Enter in the middle of a key's sequence")

    # Two lines sent at once: the second is not lost while the first runs.
    at_prompt()
    keys("1 + 1\r2 + 2\r")
    read_until(result(2), "the first of two lines typed ahead")
    read_until(result(4), "the second of two lines typed ahead")

    # An open bracket asks for more, and the whole comes back as one entry.
    enter("(3 +\r", r"  \.\.\. ", "the prompt for the rest of a statement")
    keys("4)\r")
    read_until(result(7), "a statement typed over two lines")
    enter(UP + "\r", result(7), "up arrow brings back both lines as one")

    # A paste of several lines, with no line end after the last: it waits
    # for Enter, then runs as a whole.
    enter(PASTE + "traits integer addSlots: (|\n"
                  "    twice = ( | t |\n"
                  "        t := self * 2.\n"
                  "        ^ t )\n"
                  "|)" + PASTED,
          r"  \.\.\. \|\)", "the last pasted line, waiting for Enter")
    keys("\r")
    read_until(r"timesRepeat:\. twice \|\)\r\n", "a pasted definition")
    enter("21 twice\r", result(42), "the pasted method works")
    enter(UP + UP + "\r", r"timesRepeat:\. twice \|\)\r\n",
          "a paste comes back from history")

    # A paste that ends with a line end runs at once, and like a file: a
    # statement may go on to the next line with no bracket open.
    enter(PASTE + "x := 5.\r\nx > 3\r\n    ifTrue: [ 'big' ]\r\n"
                  "    ifFalse: [ 'small' ]\r\n" + PASTED,
          r"\n5\r\n'big'\r\n", "pasted lines run as one piece of source")

    # Nothing in a paste is an editing key: Ctrl-A here does not move.
    enter(PASTE + "1 + 1\x010" + PASTED + "\r", result(11),
          "a control character in a paste is dropped")

    # A paste goes in where the cursor is.
    enter("2 * " + PASTE + "(3 + 4)" + PASTED + "\r", result(14),
          "a paste into a line being typed")

    # A line end inside a string is part of the string, and stays one when
    # the statement comes back from history.
    enter(PASTE + "'a\nb' size\n" + PASTED, result(3),
          "a pasted string of two lines")
    enter(UP + "\r", result(3), "the same string from history")

    # A statement that fails beneath its first send is kept. The prompt
    # counts the turns being kept; one is put right and run again, and the
    # statement finishes with the value it would have had.
    enter("o := (| inc: x = ( x succ ) |)\r", r"\(\| inc: \|\)\r\n",
          "an object to fail in")
    enter("(o inc: 4) + 100\r",
          r"error: 'succ' is not understood by the integer 4\r\n"
          r"  in inc:\r\n  in <top>\r\nhalted: `debug` is this turn",
          "an error keeps the turn")
    read_until(r"skep\[1\]> ", "the prompt counts the halted turns")
    keys("debug stack\r")
    read_until(r"\{inc:\. <top>\}\r\n", "the contexts of the halted turn")
    enter("traits integer addSlot: succ = ( self + 1 )\r", r"succ \|\)\r\n",
          "a method added while the turn is halted")
    # A step runs what failed again, now that it can, and stops inside it.
    # What the prompt shows then is written in Skep, by the image.
    enter("debug step\r", r"succ is about to send \+ to 4\r\n",
          "a step into the new method")
    read_until(r"skep\[1\]> ", "still halted after a step")
    keys("debug retry\r")
    read_until(result(105), "the halted statement finishes with its value")
    read_until(r"\rskep> ", "nothing is kept any more")

    keys("exit\r")
    _, status = os.waitpid(pid, 0)
    if status != 0:
        sys.exit("repl: exit left status %d" % status)


main()
