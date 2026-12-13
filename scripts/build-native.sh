#!/bin/sh
# One-time build for the unified native C99 agy-tune engine (~2ms latency).
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PLUGIN_DIR=$(dirname -- "$SCRIPT_DIR")
OUT_DIR="$PLUGIN_DIR/bin"
OUT_BIN="$OUT_DIR/agy-tune"

mkdir -p "$OUT_DIR"

CC_BIN="${CC:-cc}"
if ! command -v "$CC_BIN" >/dev/null 2>&1; then
  echo "agy-tune: no C compiler found ($CC_BIN); fallback.py active." >&2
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
ln -sf agy-tune "$OUT_DIR/context-guard"
echo "agy-tune: built native engine at $OUT_BIN"
