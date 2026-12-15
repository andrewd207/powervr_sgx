#!/bin/sh
# SPDX-License-Identifier: MIT
# The jobdiff tests. Each case is a small handwritten dump pair under cases/;
# run.sh checks what jobdiff reports. jobdiff exits 0 when the two dumps match
# and 1 when they do not, so every run here is expected to fail sometimes.
#
#   tests/run.sh path/to/jobdiff        (default: ./jobdiff)
set -u

TOOL=${1:-./jobdiff}
HERE=$(dirname "$0")
CASES=$HERE/cases
OUT=${TMPDIR:-/tmp}/jobdiff-test.$$.out
pass=0
fail=0

cleanup() { rm -f "$OUT"; }
trap cleanup EXIT HUP INT TERM

# run ARGS... -- run jobdiff, keeping its exit status in STATUS and its output
# in OUT. The status is the result under test, so it is captured, not trusted.
run() {
	"$TOOL" "$@" >"$OUT" 2>&1
	STATUS=$?
}

# check NAME WANT STATUS -- compare jobdiff's exit status with what the case wants.
check() {
	name=$1
	want=$2
	got=$3
	shift 3
	if [ "$want" = "$got" ]; then
		pass=$((pass + 1))
		printf 'ok   %s\n' "$name"
	else
		fail=$((fail + 1))
		printf 'FAIL %s: wanted exit %s, got %s (%s)\n' "$name" "$want" "$got" "$*"
	fi
}

# count NAME PATTERN WANT -- count lines of jobdiff's output matching PATTERN.
count() {
	name=$1
	pattern=$2
	want=$3
	got=$(grep -c -E -- "$pattern" "$OUT" 2>/dev/null || true)
	check "$name" "$want" "$got" "lines matching $pattern"
}

if [ ! -x "$TOOL" ]; then
	printf 'jobdiff is not built or not executable: %s\n' "$TOOL" >&2
	exit 1
fi

# The same job twice: no word differs, and nothing at all is reported.
run "$CASES/same-a.jd" "$CASES/same-b.jd"
check "identical: matching jobs exit 0" 0 "$STATUS"
count "identical: nothing reported" '^(cmd|kick|ext[0-9]|bo[0-9])' 0
count "identical: one summary per section" '^summary:' 7

# One word changed: the command's pixel event program's data rows.
run "$CASES/same-a.jd" "$CASES/changed.jd"
check "changed word: differing jobs exit 1" 1 "$STATUS"
count "changed word: exactly one line" '^(cmd|kick|ext[0-9]|bo[0-9])[0-9]*\[[0-9]+\]' 1
count "changed word: the field is named" '\(pixel_event_pds_rows\)' 1
count "changed word: the raw words show" 'A=00000003 B=00000004' 1
count "changed word: a summary per section" '^summary:' 7

# The same job with every buffer somewhere else. Masked, the move is invisible;
# comparing raw words, every pointer shows it.
run "$CASES/same-a.jd" "$CASES/relocated.jd"
check "relocated: masking hides the move" 0 "$STATUS"
count "relocated: nothing reported" '^(cmd|kick|ext[0-9]|bo[0-9])' 0

run -a "$CASES/same-a.jd" "$CASES/relocated.jd"
check "relocated -a: raw words show the move" 1 "$STATUS"
count "relocated -a: the pointers differ" '^(cmd|ext[0-9])' 5
count "relocated -a: the buffers show it too" '^(bo[0-9])' 5

# An extension only one job has, and a buffer only one job points at: each is
# named as present on one side alone.
run "$CASES/same-a.jd" "$CASES/extra-ext.jd"
check "extra extension: differing jobs exit 1" 1 "$STATUS"
count "extra extension: named as one-sided" 'only in' 1
count "extra extension: its words count as words" '^summary: ext7' 1

run "$CASES/same-a.jd" "$CASES/extra-bo.jd"
check "extra buffer: differing jobs exit 1" 1 "$STATUS"
count "extra buffer: the kick is named" '^summary: kick0' 1
count "extra buffer: both are named one-sided" 'only in' 2

# The older dump format, which marks a buffer with '@' and gives no size.
run "$CASES/old-a.jd" "$CASES/old-a.jd"
check "old format: matching jobs exit 0" 0 "$STATUS"
run "$CASES/old-a.jd" "$CASES/old-b.jd"
check "old format: differing jobs exit 1" 1 "$STATUS"
count "old format: the field is named" '\(pixel_event_pds_rows\)' 1

# The lines the current dumper writes that are not part of a job: an uploaded
# code buffer, a create ioctl's arguments and a patch note. The buffer compares;
# the other two are passed over and must not fold into the section before them.
run "$CASES/code-a.jd" "$CASES/code-a.jd"
check "code buffer: matching jobs exit 0" 0 "$STATUS"
count "code buffer: the buffer is compared" '^summary: bo5' 1
run "$CASES/code-a.jd" "$CASES/code-b.jd"
check "code buffer: the patch note is not a job word" 0 "$STATUS"
run "$CASES/same-a.jd" "$CASES/code-a.jd"
check "code buffer: the extra buffer is named" 1 "$STATUS"
count "code buffer: named as one-sided" 'only in' 1

printf '\n%d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]