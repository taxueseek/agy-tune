#!/bin/sh
# Fast zero-fork router for agy-tune PreToolUse context-guard hook.
# Uses compiled native C binary if built via ./scripts/build-native.sh,
# otherwise falls back seamlessly to stdlib Python 3. Fails open on error.
set -eu

# Fast path when invoked from plugin root (Antigravity default hook cwd)
if [ -x ./bin/context-guard ]; then
  exec ./bin/context-guard
fi

case "$0" in
  */*) SCRIPT_DIR=${0%/*} ;;
  *)   SCRIPT_DIR=. ;;
esac
PLUGIN_DIR=${SCRIPT_DIR%/scripts}
[ "$PLUGIN_DIR" = "$SCRIPT_DIR" ] && PLUGIN_DIR="$SCRIPT_DIR/.."

if [ -x "$PLUGIN_DIR/bin/context-guard" ]; then
  exec "$PLUGIN_DIR/bin/context-guard"
fi

if command -v python3 >/dev/null 2>&1; then
  exec python3 "$SCRIPT_DIR/context_guard.py"
fi

printf '{"decision":"allow"}\n'
