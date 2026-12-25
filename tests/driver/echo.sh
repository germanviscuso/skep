#!/bin/sh
# A stand-in for a model, for testing the pipe to a driver. It answers each
# request with a method that returns the selector's own name as a string,
# which only makes sense for selectors without arguments.
while IFS= read -r line; do
    [ "$line" = "ask" ] || continue
    sel=""
    while IFS= read -r line && [ "$line" != "." ]; do
        case $line in
            "selector: #"*) sel=${line#"selector: #"} ;;
        esac
    done
    printf "reply\n%s = ( '%s' )\n.\n" "$sel" "$sel"
done
