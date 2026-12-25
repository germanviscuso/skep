#!/bin/sh
# Run tests/live/*.skep against a real model.
#
#   tests/live/run.sh path/to/skep [model ...]        or:  make live
#
# The endpoint is any server with an OpenAI-compatible chat route. It comes
# from SKEP_MODEL_URL (ending in /v1) and SKEP_MODEL_KEY, or, when those are
# not set, from LITELLM_ENDPOINT and LITELLM_MASTER_KEY. Either pair can be
# exported or kept in .env.local at the top of the repository, which git
# ignores. Nothing else in that file is used: to run against a paid endpoint
# you have to point SKEP_MODEL_URL and SKEP_MODEL_KEY at it yourself.
#
# Models are named on the command line, or in SKEP_LIVE_MODELS, or default
# to the one below. For each model and each program this
#
#   1. runs the program with the driver, recording the model's replies;
#   2. runs it again from that recording alone, with no model;
#   3. compares the second run with NAME.expected.
#
# The first run's transcript, with every request sent, and the recording are
# kept in tests/live/out/MODEL/ for reading afterwards.

bin=$1
[ $# -gt 0 ] && shift
dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dir/../.." && pwd)
models=${*:-${SKEP_LIVE_MODELS:-xai.grok-4.3}}

if [ -z "$bin" ] || [ ! -x "$bin" ]; then
    echo "usage: tests/live/run.sh path/to/skep [model ...]" >&2
    exit 2
fi
if [ -f "$root/.env.local" ]; then
    . "$root/.env.local"
fi
SKEP_MODEL_URL=${SKEP_MODEL_URL:-$LITELLM_ENDPOINT}
SKEP_MODEL_KEY=${SKEP_MODEL_KEY:-$LITELLM_MASTER_KEY}
if [ -z "$SKEP_MODEL_URL" ]; then
    echo "live tests: set SKEP_MODEL_URL (or LITELLM_ENDPOINT), in the" >&2
    echo "environment or in $root/.env.local" >&2
    exit 2
fi
export SKEP_MODEL_URL SKEP_MODEL_KEY

fail=0
for model in $models; do
    out="$dir/out/$(printf '%s' "$model" | tr -c 'A-Za-z0-9._-' '_')"
    mkdir -p "$out"
    echo "$model"
    for t in "$dir"/*.skep; do
        name=$(basename "$t" .skep)
        SKEP_MODEL_NAME=$model "$bin" --keep-going --show-requests \
            --driver "python3 \"$root/tools/skep-driver.py\"" \
            --record "$out/$name.replies" "$t" > "$out/$name.log" 2>&1
        "$bin" --keep-going --replay "$out/$name.replies" "$t" \
            > "$out/$name.out" 2>&1
        if ! grep -q '^reply$' "$out/$name.replies" &&
            grep -q 'the model could not be reached' "$out/$name.replies"; then
            # Nothing came back at all: this is the endpoint, not the model.
            printf '  not tested: %s\n' \
                "$(grep -m 1 'could not be reached' "$out/$name.replies")"
            fail=1
            break
        fi
        asked=$(grep -c '^--- request$' "$out/$name.log")
        rejected=$(grep -c '^rejected: ' "$out/$name.log")
        if cmp -s "$out/$name.out" "$dir/$name.expected"; then
            verdict=pass
        else
            verdict=FAIL
            fail=1
        fi
        printf '  %-8s %s  %s requests, %s sent back\n' \
            "$name" "$verdict" "$asked" "$rejected"
        [ $verdict = FAIL ] &&
            diff "$dir/$name.expected" "$out/$name.out" | head -12 | sed 's/^/      /'
    done
done
[ $fail -eq 0 ] || echo "see tests/live/out/ for transcripts and recordings"
exit $fail
