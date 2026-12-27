#!/bin/bash
# Time each benchmark, best of RUNS runs (default 5), in seconds.
#
#   bench/run.sh [path/to/skep]
#
# Skep is always timed. Python and Lua are timed when an interpreter is
# found; set PYTHON or LUA to choose one (LUA may be "luatex --luaonly").

skep=${1:-build/skep}
dir=$(dirname "$0")
python=${PYTHON:-$(command -v python3)}
lua=${LUA:-$(command -v lua5.4 || command -v lua || (command -v luatex >/dev/null && echo "luatex --luaonly"))}

best() {
    local best=""
    for _ in $(seq "${RUNS:-5}"); do
        local s e t
        s=$(date +%s.%N)
        "$@" >/dev/null 2>&1 || { echo "fail"; return; }
        e=$(date +%s.%N)
        t=$(echo "$e - $s" | bc -l)
        if [ -z "$best" ] || [ "$(echo "$t < $best" | bc -l)" = 1 ]; then best=$t; fi
    done
    printf "%.3f" "$best"
}

printf "%-10s %8s %8s %8s\n" benchmark skep python lua
for f in "$dir"/*.skep; do
    name=$(basename "$f" .skep)
    [ "$name" = threads ] && continue # a tool, not a benchmark
    s=$(best "$skep" "$f")
    p="-"; l="-"
    [ -n "$python" ] && [ -f "$dir/$name.py" ] && p=$(best $python "$dir/$name.py")
    [ -n "$lua" ] && [ -f "$dir/$name.lua" ] && l=$(best $lua "$dir/$name.lua")
    printf "%-10s %8s %8s %8s\n" "$name" "$s" "$p" "$l"
done
