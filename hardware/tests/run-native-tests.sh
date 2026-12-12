#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BINARY="${TMPDIR:-/tmp}/rtr-radio-native-tests"
g++ -std=c++17 -Wall -Wextra -Werror \
  "$ROOT/hardware/tests/rtr_scheduler_test.cpp" -o "$BINARY"
"$BINARY"
rm -f "$BINARY"
