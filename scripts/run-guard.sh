#!/bin/sh
# Fast router for agy-tune PreToolUse context-guard hook.
# Uses compiled native C binary (~7ms) if built via ./scripts/build-native.sh,
# otherwise falls back seamlessly to stdlib Python 3. Fails open on error.
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PLUGIN_DIR=$(dirname -- "$SCRIPT_DIR")
NATIVE_BIN="$PLUGIN_DIR/bin/context-guard"

if [ -x "$NATIVE_BIN" ]; then
  exec "$NATIVE_BIN"
fi

if command -v python3 >/dev/null 2>&1; then
  exec python3 "$SCRIPT_DIR/context_guard.py"
fi

printf '{"decision":"allow"}\n'
