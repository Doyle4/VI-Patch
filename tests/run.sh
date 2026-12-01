#!/bin/sh
# Native tests of the payload logic that does not need the PS5 (src/colorfilter.h). Run from anywhere.
set -e
cd "$(dirname "$0")/.."
OUT=${TMPDIR:-/tmp}/vip-tests
mkdir -p "$OUT"
clang -std=c11 -Wall -Wextra -Werror -O1 -I src -o "$OUT/test_colorfilter" tests/test_colorfilter.c
"$OUT/test_colorfilter"
