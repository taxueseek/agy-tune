#!/bin/sh
# Optional one-time build for the native C context-guard binary (~7ms latency).
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PLUGIN_DIR=$(dirname -- "$SCRIPT_DIR")
OUT_DIR="$PLUGIN_DIR/bin"
OUT_BIN="$OUT_DIR/context-guard"

mkdir -p "$OUT_DIR"

CC_BIN="${CC:-cc}"
if ! command -v "$CC_BIN" >/dev/null 2>&1; then
  echo "agy-tune: no C compiler found ($CC_BIN); hook will continue using Python fallback." >&2
  exit 1
fi

if "$CC_BIN" -O3 -flto -std=c99 -Wall -Wextra -Werror "$SCRIPT_DIR/context_guard.c" -o "$OUT_BIN" 2>/dev/null; then
  :
else
  "$CC_BIN" -O3 -std=c99 -Wall -Wextra -Werror "$SCRIPT_DIR/context_guard.c" -o "$OUT_BIN"
fi
if command -v strip >/dev/null 2>&1; then
  strip -x "$OUT_BIN" 2>/dev/null || strip "$OUT_BIN" 2>/dev/null || true
fi
chmod 755 "$OUT_BIN"
echo "agy-tune: built native guard at $OUT_BIN"
