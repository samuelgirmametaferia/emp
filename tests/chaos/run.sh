#!/bin/sh
# The other tests run under the memory checker, where chaos functions stay checked. These run the
# unchecked versions: a bad index must still stop the program, and a wrong answer must be noticed.
cd "$(dirname "$0")/../.." || exit 1
bad=0
for o in -O0 -O2 -O3; do
    build/emp run $o tests/run/chaos.em 2>&1 | sed 's/^panic at .*:\([0-9]*\): /panic at \1: /' | sort > build/chaos.got
    sort tests/run/chaos.out | cmp -s - build/chaos.got || { echo "FAIL chaos $o"; cat build/chaos.got; bad=1; }
done
got=$(build/emp run -O3 --chaos-report tests/chaos/wrong.em 2>&1)
case "$got" in 0.0*"1 wrong"*"moved to the checked version"*) ;; *) echo "FAIL a wrong answer was not noticed: $got"; bad=1;; esac
[ $bad = 0 ] && echo "chaos: all passed"
exit $bad
