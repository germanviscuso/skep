#!/bin/sh
# Run every tests/threads/*.skep on four threads and compare with its
# .expected file. These are programs whose output does not depend on the
# order in which vats run, which on several threads is not the same from
# run to run. Each is run on one thread first, then TIMES times in each of
# three ways: with ordinary slices, with slices of 7 units of fuel, so
# that every turn is cut and taken up again many times over, and with a
# collection at every allocation.
#
#   tests/threads.sh path/to/skep [TIMES]
#
# Under `make tsan` the program is built with the thread sanitizer, which
# reports a word touched by two threads without the lock whether or not
# it went wrong that time; a report lands in the output and fails the run.

bin=$1
times=${2:-5}
dir=$(dirname "$0")/threads
fail=0
count=0

one() {
    count=$((count + 1))
    out=$("$bin" --keep-going $2 "$dir/$1.skep" 2>&1)
    if [ "$out" != "$(cat "$dir/$1.expected")" ]; then
        echo "FAIL threads $1 ($2)"
        echo "$out" | diff "$dir/$1.expected" - | head -30
        fail=1
        return 1
    fi
}

for t in "$dir"/*.skep; do
    name=$(basename "$t" .skep)
    one "$name" "" || continue
    k=0
    while [ $k -lt "$times" ]; do
        k=$((k + 1))
        one "$name" "--threads 4" || break
        one "$name" "--threads 4 --slice 7" || break
        one "$name" "--threads 3 --slice 200 --gc-stress" || break
    done
done

# With a journal the image runs on one thread, and the program says so.
count=$((count + 1))
out=$("$bin" --threads 2 --journal /dev/null -e "1" 2>&1)
case $out in
    *"--threads cannot be used with it yet"*) ;;
    *) echo "FAIL threads with a journal: $out"; fail=1 ;;
esac

[ $fail -eq 0 ] && echo "ok: $count runs on several threads" || echo "some thread tests FAILED"
exit $fail
