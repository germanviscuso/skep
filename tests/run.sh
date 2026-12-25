#!/bin/sh
# Run every tests/*.skep three ways and compare with its .expected file:
#   normal, collecting on every allocation, and with 7 units of fuel per
#   slice. All three must print exactly the same thing.
# Files named slow_* run in normal mode only.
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
    if [ "$update" = "--update" ]; then
        "$bin" --keep-going "$t" > "$exp" 2>&1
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
        out=$("$bin" --keep-going $flags "$t" 2>&1)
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

if [ $fail -eq 0 ]; then
    echo "ok: $count runs passed"
else
    echo "some tests FAILED"
fi
exit $fail
