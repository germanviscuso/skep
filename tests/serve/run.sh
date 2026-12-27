#!/bin/sh
# An image that stays up (--serve) and those that speak to it (--ask).
#
#   tests/serve/run.sh [path/to/skep]
#
# One server, several askers one after another: what one defines the next
# finds; a statement that fails answers `error` and the asker's status
# says so, and so does a text that is no statement, and one that names a
# primitive, which nothing that comes from outside may; a prompt on a
# pipe is a prompt for the served image, and a promise it is shown has
# its answer by the next line; a second server at the same place is
# refused; after `--stop` nothing is there.
# Then the same with a journal: the server answers while one of its vats
# works something out, is stopped and started again from its journal, and
# what was defined is still there.
skep=${1:-build/skep}
here=$(dirname "$0")
dir=$(mktemp -d /tmp/skep-serve.XXXXXX) || exit 1
at=$dir/s
trap 'kill $server 2>/dev/null; rm -rf "$dir"' EXIT

# A server that goes on from a journal does again what the journal says
# was done before it listens, the long sum below included: under a
# sanitizer that is some seconds.
up() {
    "$@" &
    server=$!
    waited=0
    while [ "$waited" -lt 600 ]; do
        [ -S "$at" ] && return 0
        sleep 0.1
        waited=$((waited + 1))
    done
    echo "FAIL an image served and asked: the server did not come up" >&3
    return 1
}
exec 3>&1 # what the test itself says, past where the askers' output goes

{
    up "$skep" --serve "$at" || exit 1
    "$skep" --ask "$at" -e "3 + 4"
    "$skep" --ask "$at" -e "shop := (| stock := 5. sell: n = ( stock := stock - n. ^ stock ) |)."
    "$skep" --ask "$at" -e "shop sell: 2"
    "$skep" --ask "$at" -e "'said' printLine. shop foo. 'not reached' printLine" 2>&1
    echo "status $?"
    "$skep" --ask "$at" -e "3 +" 2>&1
    "$skep" --ask "$at" -e "3 _NumAdd: 4" 2>&1
    "$skep" --ask "$at" "$here/more.skep"
    printf 'shop stock\np := (traits vat spawn: (| twice: n = ( n * 2 ) |)) <- twice: 21.\np\nexit\n' |
        "$skep" --ask "$at"
    echo
    "$skep" --serve "$at" 2>&1 | sed "s|$at|PATH|"
    "$skep" --ask "$at" --stop
    echo "stopped $?"
    wait $server
    "$skep" --ask "$at" -e "1" 2>&1 | sed "s|$at|PATH|"

    echo "with a journal:"
    up "$skep" --journal "$dir/j" --serve "$at" || exit 1
    "$skep" --ask "$at" -e "kept := 41. kept"
    # A vat is given a long sum to do, and the image goes on answering
    # while it does it: the promise is asked for before it can have its
    # answer. One thread and a journal.
    "$skep" --ask "$at" -e "worker := traits vat spawn: (| fib: n = ( n < 2 ifTrue: [ n ] ifFalse: [ (self fib: n - 1) + (self fib: n - 2) ] ) |). slow := worker <- fib: 31."
    "$skep" --ask "$at" -e "slow"
    "$skep" --ask "$at" --stop
    wait $server
    up "$skep" --journal "$dir/j" --serve "$at" || exit 1
    "$skep" --ask "$at" -e "kept + 1"
    "$skep" --ask "$at" --stop
    wait $server
} > "$dir/out" 2>&1

if cmp -s "$dir/out" "$here/expected"; then
    echo "ok: an image served and asked"
else
    echo "FAIL an image served and asked"
    diff "$here/expected" "$dir/out"
    exit 1
fi
