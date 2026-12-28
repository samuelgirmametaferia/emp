#!/bin/sh
# Turns the library and the runtime into C arrays.
cd "$(dirname "$0")/.." || exit 1
one() { printf 'const char %s[] = {' "$1"; od -An -v -tu1 "$2" | sed 's/  */ /g; s/^ //; s/ *$//; s/ /,/g; s/$/,/; /^,$/d'; echo '0};'; }
one std_source std/std.em
one rt_source rt/rt.c
