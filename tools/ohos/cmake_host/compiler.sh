#!/bin/sh
set -eu
driver=${0##*/}
output=a.out
next=0
for arg in "$@"; do
    case "$arg" in
        -c|-E|-S|-fsyntax-only|--version|-dump*|-print-*) exec "$driver" "$@" ;;
        -o) next=1; continue ;;
    esac
    if [ "$next" = 1 ]; then
        output=$arg
        next=0
    fi
done
"$driver" "$@"
if [ -f "$output" ]; then
    private=$(mktemp -d "${TMPDIR:?}/cmake-host-sign.XXXXXX")
    trap 'rm -rf "${private:?}"' EXIT
    llvm-objcopy --remove-section=.codesign "$output" "$private/unsigned"
    binary-sign-tool sign -inFile "$private/unsigned" -outFile "$private/signed" -selfSign 1 >/dev/null
    cp "$private/signed" "$output"
    chmod 700 "$output"
fi
