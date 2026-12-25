#!/usr/bin/env python3
"""Drive the REPL through a pseudo-terminal and check the line editor.

    tests/repl/keys.py path/to/skep

Types at the prompt the way a person would: text, arrow keys, Home, Delete,
Backspace, and `exit`. Prints nothing and exits 0 when every step behaves.
"""
import os
import pty
import re
import select
import sys
import time

UP, DOWN, RIGHT, LEFT = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
HOME, END, DELETE, BACKSPACE = "\x1b[H", "\x1b[F", "\x1b[3~", "\x7f"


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

    read_until(r"skep> ", "first prompt")
    keys("3 + 4\r")
    read_until(result(7), "a typed line")

    keys(UP + "\r")
    read_until(result(7), "up arrow brings the last line back")

    keys("2 + 5" + HOME + DELETE + "40\r")
    read_until(result(45), "Home, Delete and typing at the start")

    keys("100 + 26" + LEFT + BACKSPACE + "\r")
    read_until(result(106), "left arrow and Backspace inside the line")

    keys("1 + 1" + LEFT * 5 + RIGHT + "9" + END + "0\r")
    read_until(result(29), "moving both ways, then End")

    keys(UP + UP + UP + DOWN + "\r")
    read_until(result(106), "down arrow after going back three lines")

    keys("5 +" + UP + DOWN + " 6\r")
    read_until(result(11), "a half-typed line survives a look at history")

    keys("'año'" + LEFT + LEFT + BACKSPACE + "\r")
    read_until(r"\n'ao'\r\n", "Backspace removes a whole accented letter")

    keys("oops\x03")
    read_until(r"\^C\r\n\r?skep> ", "Ctrl-C abandons the line")

    keys("exit\r")
    _, status = os.waitpid(pid, 0)
    if status != 0:
        sys.exit("repl: exit left status %d" % status)


main()
