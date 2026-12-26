#!/bin/sh
# Run every tests/*.skep three ways and compare with its .expected file:
#   normal, collecting on every allocation, and with 7 units of fuel per
#   slice. All three must print exactly the same thing.
# Files named slow_* run in normal mode only.
# A test with a NAME.replies file is given the port `model`, answered from
# that file, and prints each request it makes.
#
#   tests/run.sh path/to/skep [--update]

bin=$1
dir=$(dirname "$0")
update=$2
fail=0
count=0

for t in "$dir"/*.skep; do
    name=$(basename "$t" .skep)
    exp="$dir/$name.expected"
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
            fuel) flags="--fuel 7" ;;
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

if [ $fail -eq 0 ]; then
    echo "ok: $count runs passed"
else
    echo "some tests FAILED"
fi
exit $fail
