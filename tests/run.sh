#!/bin/sh
# Runs every program in tests/run natively under the memory checker and in the browser version,
# and checks that every program in tests/errors is refused with the expected code.
cd "$(dirname "$0")/.." || exit 1
export tmp=$(mktemp -d)
one() {
    n=$(basename "$1" .em)
    build/emp run --sanitize "$1" > "$tmp/$n.out" 2> "$tmp/$n.err"
    if ! cat "$tmp/$n.err" "$tmp/$n.out" | sed 's/^panic at .*:\([0-9]*\): /panic at \1: /' | diff - "tests/run/$n.out" > "$tmp/$n.diff"; then echo "FAIL $n"; head -12 "$tmp/$n.diff"; else echo "ok   $n"; fi
    [ -f web/empc.wasm ] || return
    node web/cli.mjs "$1" > "$tmp/$n.web" 2> "$tmp/$n.weberr"
    if ! cat "$tmp/$n.weberr" "$tmp/$n.web" | sed 's/^panic at .*:\([0-9]*\): /panic at \1: /' | diff - "tests/run/$n.out" > "$tmp/$n.diff"; then echo "FAIL $n in the browser version"; head -12 "$tmp/$n.diff"; else echo "ok   $n in the browser version"; fi
}
refused() {
    want=$(cut -d' ' -f2 "$1.head")
    got=$(build/emp check "$1" 2>&1 | sed -n 's/^error\[\(E[0-9]*\)\].*/\1/p' | head -1)
    if [ "$got" = "$want" ]; then echo "ok   $(cat "$1.head")"; else echo "FAIL $(cat "$1.head") (got ${got:-nothing})"; build/emp check "$1" 2>&1 | head -4; fi
}
if [ "$1" = one ]; then one "$2"; exit; fi
if [ "$1" = refused ]; then refused "$2"; exit; fi
awk -v dir="$tmp" '/^### /{n++; out = sprintf("%s/e%03d.em", dir, n); print > (out ".head"); next} {print > out}' tests/errors/all.txt
{ ls tests/run/*.em | xargs -P 4 -n 1 "$0" one; ls "$tmp"/e*.em | xargs -P 6 -n 1 "$0" refused; } > "$tmp/log"
grep -v '^ok' "$tmp/log"
echo "$(grep -c '^ok' "$tmp/log") passed, $(grep -c '^FAIL' "$tmp/log") failed"
! grep -q '^FAIL' "$tmp/log"; code=$?
rm -r "$tmp"
exit $code
