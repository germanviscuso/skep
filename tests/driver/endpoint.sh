#!/bin/sh
# A stand-in for a chat endpoint, for testing tools/driver.skep with no
# network: SKEP_MODEL_COMMAND names it. It is given the request as the
# driver would send it to curl, and answers as an endpoint and curl would:
# a body, a line's end, the HTTP status.
#
# What it answers depends on the selector the request asks for, which is
# in the user's message: `fenced` gets a method inside a code fence, with
# a quote, a line's end and a character beyond ASCII to carry through
# JSON; `missing` gets a 404; `broken` gets a body that is not JSON; and
# `silent` an answer with no text. The request must itself be JSON that
# names the model and carries the primer.
request=$(cat)
case $request in
    '{"model":"stand-in","temperature":0,"messages":[{"role":"system","content":"You write one method'*) ;;
    *) printf 'the request was not what a driver sends\n400'; exit 0 ;;
esac
case $request in
    *'selector: #fenced'*)
        printf '%s\n200' '{"id":"1","choices":[{"index":0,"message":{"role":"assistant","content":"```skep\nfenced = ( '"'"'caf\u00e9 \"here\"'"'"' )\n```\n"}}],"usage":{"total_tokens":12}}' ;;
    *'selector: #missing'*)
        printf '%s\n404' '{"error": {"message": "no such model:
   stand-in"}}' ;;
    *'selector: #broken'*)
        printf '%s\n200' '{"choices": [' ;;
    *'selector: #silent'*)
        printf '%s\n200' '{"choices":[{"message":{"role":"assistant","content":null}}]}' ;;
    *)
        printf '%s\n200' '{"choices":[{"message":{"content":"plain = ( 7 )"}}]}' ;;
esac
