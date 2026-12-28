#!/bin/sh
# Run every tests/*.skep three ways and compare with its .expected file:
#   normal, collecting on every allocation, and with 7 units of fuel per
#   slice. All three must print exactly the same thing. The third also
#   has the VM check every method its compiler makes (--verify): the
#   verifier must pass all that the suite compiles.
# Files named slow_* run in normal mode only. Files named run_* are not
# tests but programs that run tests (run_threads.skep), and are passed over.
# A test with a NAME.replies file is given the port `model`, answered from
# that file, and prints each request it makes.
#
#   tests/run.sh path/to/skep [--update | --kernel]
#
# --kernel is for a program built with the kernel alone: the tests named
# in libraries.txt, which are about a library, are left out, and so is
# everything after the first loop, which uses the clock.

bin=$1
dir=$(dirname "$0")
update=$2
fail=0
count=0
alone=0
[ "$2" = "--kernel" ] && alone=1

# For a test that starts another skep (tests/server.skep): where it is,
# and where these tests are.
case $bin in /*) SKEP=$bin ;; *) SKEP=$PWD/$bin ;; esac
SKEP_TESTS=$(cd "$dir" && pwd)
export SKEP SKEP_TESTS

for t in "$dir"/*.skep; do
    name=$(basename "$t" .skep)
    case $name in run_*) continue ;; esac
    exp="$dir/$name.expected"
    [ $alone -eq 1 ] && grep -qx "$name" "$dir/libraries.txt" && continue
    port=""
    [ -f "$dir/$name.replies" ] &&
        port="--replay $dir/$name.replies --show-requests"
    if [ "$update" = "--update" ]; then
        "$bin" --keep-going $port "$t" > "$exp" 2>&1
        echo "updated $name"
        continue
    fi
    case $name in
        slow_*) modes="normal" ;;
        *) modes="normal stress fuel" ;;
    esac
    for mode in $modes; do
        case $mode in
            normal) flags="" ;;
            stress) flags="--gc-stress" ;;
            fuel) flags="--fuel 7 --verify" ;;
        esac
        count=$((count + 1))
        out=$("$bin" --keep-going $flags $port "$t" 2>&1)
        if [ "$out" != "$(cat "$exp")" ]; then
            echo "FAIL $name ($mode)"
            echo "$out" | diff "$exp" - | head -20
            fail=1
        fi
    done
done
[ "$update" = "--update" ] && exit 0
if [ $alone -eq 1 ]; then
    [ $fail -eq 0 ] && echo "ok: $count runs passed" || echo "some tests FAILED"
    exit $fail
fi

# Fuel slicing must really be slicing: a low-fuel run has to yield.
count=$((count + 1))
if ! "$bin" --keep-going --fuel 7 --stats "$dir/blocks.skep" 2>&1 | grep -q 'yields [1-9]'; then
    echo "FAIL fuel run did not yield"
    fail=1
fi

# Inline caches must really be answering sends.
count=$((count + 1))
if ! "$bin" --keep-going --stats "$dir/caches.skep" 2>&1 | grep -q 'cache hits [1-9]'; then
    echo "FAIL no inline cache hits"
    fail=1
fi

# The same program must execute the same bytecodes however it is sliced
# and whenever the collector runs.
count=$((count + 1))
a=$("$bin" --keep-going --stats "$dir/blocks.skep" 2>&1 | grep -o 'bytecodes [0-9]*')
b=$("$bin" --keep-going --stats --fuel 7 "$dir/blocks.skep" 2>&1 | grep -o 'bytecodes [0-9]*')
c=$("$bin" --keep-going --stats --gc-stress "$dir/blocks.skep" 2>&1 | grep -o 'bytecodes [0-9]*')
if [ -z "$a" ] || [ "$a" != "$b" ] || [ "$a" != "$c" ]; then
    echo "FAIL bytecode counts differ between modes: $a / $b / $c"
    fail=1
fi

# The same holds with several vats: which turn runs next must not depend
# on the slicing, so the image as a whole executes the same bytecodes. That
# includes vats being stopped and ended, errors going to supervisors, and
# turns being halted and taken up again.
strip() { echo "$1" | sed -e 's/, yields [0-9]*//' -e 's/allocated.*bytes, vats/vats/'; }
for name in vats vats_objects debug debug_edges stepping; do
    count=$((count + 1))
    port=""
    [ -f "$dir/$name.replies" ] && port="--replay $dir/$name.replies"
    a=$("$bin" --keep-going --stats $port "$dir/$name.skep" 2>&1 | grep -o 'bytecodes [0-9]*.*')
    b=$("$bin" --keep-going --stats --fuel 7 $port "$dir/$name.skep" 2>&1 | grep -o 'bytecodes [0-9]*.*')
    c=$("$bin" --keep-going --stats --gc-stress $port "$dir/$name.skep" 2>&1 | grep -o 'bytecodes [0-9]*.*')
    if [ -z "$a" ] || [ "$(strip "$a")" != "$(strip "$b")" ] || [ "$(strip "$a")" != "$(strip "$c")" ]; then
        echo "FAIL $name: bytecode, vat, turn or message counts differ between modes:"
        echo "  $a"; echo "  $b"; echo "  $c"
        fail=1
    fi
    case $name:$a in
        vats*"vats 1,"*|vats*"messages 0") echo "FAIL the $name test did not use several vats: $a"; fail=1 ;;
    esac
done

# The programs that are run against real models (tests/live) must be
# satisfiable: each has reference replies that produce its expected output.
for t in "$dir"/live/*.skep; do
    name=$(basename "$t" .skep)
    count=$((count + 1))
    out=$("$bin" --keep-going --replay "$dir/live/$name.reference" "$t" 2>&1)
    if [ "$out" != "$(cat "$dir/live/$name.expected")" ]; then
        echo "FAIL live/$name (reference replies)"
        echo "$out" | diff "$dir/live/$name.expected" - | head -20
        fail=1
    fi
done

# When an object's own printString fails, the host shows its plain form.
count=$((count + 1))
out=$("$bin" -e 'traits integer addSlots: (| twice = ( self * 2 ) |). 3 twice' 2>&1 | sed -e 's/^(|.*|)$/PLAIN/')
if [ "$out" != "PLAIN
6" ]; then
    echo "FAIL echo of an object whose printString fails"
    echo "$out" | head -5
    fail=1
fi

# The prompt: `exit` leaves it, and what follows is not run.
count=$((count + 1))
out=$(printf '3 + 4\nexit\n9 + 9\n' | "$bin" 2>&1 | tr -d '\n')
case $out in
    *"skep> 7skep> ") ;;
    *) echo "FAIL exit at the prompt"; echo "$out"; fail=1 ;;
esac

# The line editor, driven through a pseudo-terminal: arrow keys, history,
# editing inside the line. Needs python3; skipped without it.
if command -v python3 > /dev/null 2>&1; then
    count=$((count + 1))
    if ! python3 "$dir/repl/keys.py" "$bin"; then
        echo "FAIL line editor"
        fail=1
    fi
fi

# A driver process on a pipe, and a recording of it played back, must give
# the same run.
rec=${TMPDIR:-/tmp}/skep-test-$$.replies
for how in "--driver sh\ $dir/driver/echo.sh --record $rec" "--replay $rec"; do
    count=$((count + 1))
    out=$(eval "\"\$bin\" --keep-going $how \"\$dir/driver/echo.skep\"" 2>&1)
    if [ "$out" != "$(cat "$dir/driver/echo.expected")" ]; then
        echo "FAIL driver (${how%% *})"
        echo "$out" | diff "$dir/driver/echo.expected" - | head -20
        fail=1
    fi
done
rm -f "$rec"

# What a program is given to read: lines of standard input, one that is
# empty, one without an end, and then no more.
if [ "$alone" != 1 ]; then
    count=$((count + 1))
    out=$(printf 'first line\n\nlast' | "$bin" -e \
        "{ console readLine. console readLine. console readLine. console readLine }" 2>&1)
    if [ "$out" != "{'first line'. ''. 'last'. nil}" ]; then
        echo "FAIL console"
        echo "$out"
        fail=1
    fi
fi

# What a program is told on its command line: whatever follows its file,
# options and all. And the status it says it leaves with, after which
# nothing more of the file is run.
if [ "$alone" != 1 ]; then
    count=$((count + 1))
    out=$("$bin" "$dir/tool/told.skep" one "two words" --threads "" 2>&1
        echo "status $?")
    if [ "$out" != "{'one'. 'two words'. '--threads'. ''}
4
status 4" ]; then
        echo "FAIL a program told its arguments"
        echo "$out"
        fail=1
    fi
fi

# The driver that is a Skep program (tools/driver.skep), with a stand-in
# for the endpoint in place of curl: a method that comes back in a code
# fence and through JSON's escapes, a plain one, and an endpoint that
# says no. Then the recording of it played back, which needs no driver.
if [ "$alone" != 1 ]; then
    for how in "--driver $bin\ $dir/../tools/driver.skep --record $rec" "--replay $rec"; do
        count=$((count + 1))
        out=$(export SKEP_MODEL_NAME=stand-in \
            SKEP_MODEL_COMMAND="sh $dir/driver/endpoint.sh"
            eval "\"\$bin\" --keep-going $how \"\$dir/driver/skep.skep\"" 2>&1)
        if [ "$out" != "$(cat "$dir/driver/skep.expected")" ]; then
            echo "FAIL the driver in Skep (${how%% *})"
            echo "$out" | diff "$dir/driver/skep.expected" - | head -20
            fail=1
        fi
    done
    rm -f "$rec"
fi

# A saved image: tests/image/NAME.skep saves one, a second process goes on
# from it with NAME.next, and a third with NAME.last from the image that
# one saved. NAME.flags and NAME.next.flags hold options for the first two;
# an @ in them stands for the directory of these tests.
case $bin in /*) abin=$bin ;; *) abin=$PWD/$bin ;; esac
adir=$(cd "$dir" && pwd)/image
tmp=${TMPDIR:-/tmp}/skep-test-$$.d
mkdir -p "$tmp"
flags_in() { [ -f "$1" ] && sed "s|@|$adir|g" "$1"; }
stage() { # name of the check, file of expected output, arguments
    count=$((count + 1))
    what=$1
    want=$2
    shift 2
    out=$(cd "$tmp" && "$abin" --keep-going "$@" 2>&1)
    if [ "$out" != "$(cat "$want")" ]; then
        echo "FAIL $what"
        echo "$out" | diff "$want" - | head -20
        fail=1
    fi
}
for t in "$adir"/*.skep; do
    name=$(basename "$t" .skep)
    more=$(flags_in "$adir/$name.flags")
    next=$(flags_in "$adir/$name.next.flags")
    for flags in "" "--gc-stress" "--fuel 7"; do
        rm -f "$tmp"/skep-test.*
        stage "image $name ($flags)" "$adir/$name.expected" $flags $more "$t"
        stage "image $name, loaded ($flags)" "$adir/$name.next.expected" \
            $flags $next --load skep-test.image "$adir/$name.next"
        [ -f "$adir/$name.last" ] &&
            stage "image $name, loaded again ($flags)" \
                "$adir/$name.last.expected" \
                $flags --load skep-test.again "$adir/$name.last"
    done
done
# One state of an image is one file, byte for byte: the same program run
# in two processes saves the same bytes, and an image that is loaded and
# saved at once is the file it was loaded from.
for t in "$adir"/*.skep; do
    name=$(basename "$t" .skep)
    more=$(flags_in "$adir/$name.flags")
    count=$((count + 1))
    for copy in one two; do
        rm -f "$tmp/skep-test.image"
        (cd "$tmp" && "$abin" --keep-going $more "$t" > /dev/null 2>&1)
        mv "$tmp/skep-test.image" "$tmp/skep-test.$copy"
    done
    if ! cmp -s "$tmp/skep-test.one" "$tmp/skep-test.two"; then
        echo "FAIL image $name: two runs saved different files"
        fail=1
    fi
done
count=$((count + 1))
(cd "$tmp" && "$abin" --save skep-test.image "$adir/exit.skep" > /dev/null &&
    "$abin" --load skep-test.image --save skep-test.same -e "")
if ! cmp -s "$tmp/skep-test.image" "$tmp/skep-test.same"; then
    echo "FAIL image: loaded and saved, it is not the same file"
    fail=1
fi
(cd "$tmp" && "$abin" --keep-going "$adir/world.skep" > /dev/null 2>&1)

# What is not an image, an image cut short, and one from another program
# are each refused, and say why.
printf 'not an image at all' > "$tmp/skep-test.text"
head -c 5000 "$tmp/skep-test.image" > "$tmp/skep-test.short"
cp "$tmp/skep-test.image" "$tmp/skep-test.other"
printf 'X' | dd of="$tmp/skep-test.other" bs=1 seek=8 conv=notrunc 2>/dev/null
for bad in text short other missing; do
    count=$((count + 1))
    case $bad in
        text) why="that is not a saved image" ;;
        short) why="the saved image is damaged" ;;
        other) why="the image was saved by another version of this program" ;;
        missing) why="the file could not be read" ;;
    esac
    out=$(cd "$tmp" && "$abin" --load skep-test.$bad -e "1 printLine" 2>&1)
    if [ "$out" != "skep: cannot load skep-test.$bad: $why" ]; then
        echo "FAIL image refused ($bad): $out"
        fail=1
    fi
done

# A journal. Every program of the suite is run with one, and its journal
# is then put into a new image under another slicing by fuel: the two have
# to save the same file.
for t in "$dir"/*.skep; do
    name=$(basename "$t" .skep)
    case $name in slow_* | run_*) continue ;; esac
    port=""
    [ -f "$dir/$name.replies" ] && port="--replay $adir/../$name.replies"
    count=$((count + 1))
    rm -f "$tmp"/skep-test.*
    (cd "$tmp" &&
        "$abin" --keep-going $port --journal skep-test.journal \
            --save skep-test.one "$adir/../$name.skep" > /dev/null 2>&1
        "$abin" --fuel 7 --rerun skep-test.journal --save skep-test.two \
            -e "" > /dev/null 2>&1)
    if ! cmp -s "$tmp/skep-test.one" "$tmp/skep-test.two"; then
        echo "FAIL journal of $name: the rerun saved another file"
        fail=1
    fi
done

# tests/journal: the run prints what its .expected says, and so does its
# journal put into a new image, and put into the image saved in the middle
# of the run; all three save the same file.
jdir=$(cd "$dir" && pwd)/journal
same() { # two files in $tmp, and what they are
    count=$((count + 1))
    if ! cmp -s "$tmp/$1" "$tmp/$2"; then
        echo "FAIL $3"
        fail=1
    fi
}
for flags in "" "--gc-stress" "--fuel 7"; do
    rm -f "$tmp"/skep-test.*
    stage "journal agents ($flags)" "$jdir/agents.expected" $flags \
        --journal skep-test.journal --save skep-test.end "$jdir/agents.skep"
    stage "journal agents, rerun ($flags)" "$jdir/agents.expected" $flags \
        --rerun skep-test.journal --save skep-test.end2 -e ""
    same skep-test.end skep-test.end2 "journal agents, rerun ($flags): another file"
    stage "journal agents, from the middle ($flags)" "$jdir/agents.expected" \
        $flags --load skep-test.image --rerun skep-test.journal \
        --save skep-test.end3 -e ""
    same skep-test.end skep-test.end3 \
        "journal agents, from the middle ($flags): another file"
done

# A journal cut short, as when the program stops while writing it: the
# same command goes on from the last whole entry, and what it leaves is a
# journal that can be rerun.
size=$(wc -c < "$tmp/skep-test.journal")
for cut in 200 $((size / 3)) $((size / 2)) $((size - 100)) $((size - 1)); do
    count=$((count + 1))
    head -c "$cut" "$tmp/skep-test.journal" > "$tmp/skep-test.cut"
    if ! (cd "$tmp" && "$abin" --fuel 7 --journal skep-test.cut -e "" &&
        "$abin" --fuel 7 --rerun skep-test.cut -e "") > /dev/null 2>&1; then
        echo "FAIL journal cut at $cut of $size bytes"
        fail=1
    fi
done

# Answers of ports come from the journal; --until stops a rerun early; a
# journal that was changed is noticed at the next check.
rm -f "$tmp"/skep-test.*
stage "journal asked" "$jdir/asked.expected" \
    --replay "$jdir/asked.replies" --journal skep-test.journal \
    --save skep-test.end "$jdir/asked.skep"
stage "journal asked, rerun" "$jdir/asked.expected" \
    --rerun skep-test.journal --save skep-test.end2 -e ""
same skep-test.end skep-test.end2 "journal asked, rerun: another file"
stage "journal asked, until" "$jdir/asked.until.expected" \
    --rerun skep-test.journal --until 19 -e "n"
count=$((count + 1))
if [ "$(cd "$tmp" && "$abin" --show-journal skep-test.journal | wc -l)" -ne 21 ]; then
    echo "FAIL journal asked: not 21 entries"
    fail=1
fi
LC_ALL=C sed 's/go north/go south/' "$tmp/skep-test.journal" \
    > "$tmp/skep-test.tampered"
stage "journal asked, tampered" "$jdir/asked.tampered.expected" \
    --rerun skep-test.tampered -e ""

# What is not a journal, a journal for another image, and one kept under
# other settings of the collector are refused, each with its reason.
printf 'not a journal at all, whatever its length may happen to be' \
    > "$tmp/skep-test.text"
(cd "$tmp" && "$abin" --save skep-test.other -e "y := 1" > /dev/null)
for bad in text other stress; do
    count=$((count + 1))
    case $bad in
        text)
            out=$(cd "$tmp" && "$abin" --rerun skep-test.text -e "" 2>&1)
            want="skep: cannot rerun skep-test.text: that is not a journal" ;;
        other)
            out=$(cd "$tmp" && "$abin" --load skep-test.other \
                --rerun skep-test.journal -e "" 2>&1)
            want="skep: cannot rerun skep-test.journal: the journal does not go on from this image" ;;
        stress)
            out=$(cd "$tmp" && "$abin" --gc-stress \
                --rerun skep-test.journal -e "" 2>&1)
            want="skep: cannot rerun skep-test.journal: the journal was kept under other settings of the collector (heap size, collecting at every allocation)" ;;
    esac
    if [ "$out" != "$want" ]; then
        echo "FAIL journal refused ($bad): $out"
        fail=1
    fi
done
rm -rf "$tmp"

if [ $fail -eq 0 ]; then
    echo "ok: $count runs passed"
else
    echo "some tests FAILED"
fi
exit $fail
