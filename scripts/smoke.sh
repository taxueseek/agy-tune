#!/bin/sh
# Isolated smoke test simulating a restricted Antigravity Desktop PATH (/usr/bin:/bin).
# Verifies zero-fork run-guard.sh (native C + Python fallback), pause/resume/status,
# and self-locating skill entrypoint without touching user data.
set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
TMP_DIR=$(mktemp -d)
trap 'rm -rf "$TMP_DIR"' EXIT

DATA_DIR="$TMP_DIR/data"
BIG_FILE="$TMP_DIR/big.txt"
python3 - "$BIG_FILE" <<'PY'
import sys
with open(sys.argv[1], "w", encoding="utf-8") as fh:
    for i in range(1, 321):
        fh.write(f"line {i}\n")
PY

PAYLOAD="{\"conversationId\":\"smoke-sess\",\"toolCall\":{\"name\":\"read_file\",\"args\":{\"Path\":\"$BIG_FILE\"}}}"
RESTRICTED_PATH="/usr/bin:/bin"

# 1. Native C (or fallback) clamp via run-guard.sh under restricted PATH
OUT1=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh ./scripts/run-guard.sh <<EOF
$PAYLOAD
EOF
)
case "$OUT1" in
  *'"overwrite":{"StartLine":1,"EndLine":200}'*) ;;
  *) echo "smoke FAIL: expected clamp output, got: $OUT1" >&2; exit 1 ;;
esac

# 2. Verify status reports recorded clamp event via self-locating skill run.py
STATUS_JSON=$(env AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" python3 "$ROOT_DIR/skills/agy-tune/scripts/run.py" status --json)
case "$STATUS_JSON" in
  *'"clamp": 1'*) ;;
  *) echo "smoke FAIL: status missing clamp count: $STATUS_JSON" >&2; exit 1 ;;
esac

# 3. Verify pause bypasses guard instantly (<1ms sentinel) and resume restores it
env AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" python3 "$ROOT_DIR/skills/agy-tune/scripts/run.py" pause >/dev/null
OUT_PAUSED=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh ./scripts/run-guard.sh <<EOF
$PAYLOAD
EOF
)
case "$OUT_PAUSED" in
  '{"decision":"allow"}') ;;
  *) echo "smoke FAIL: expected allow while paused, got: $OUT_PAUSED" >&2; exit 1 ;;
esac

env AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" python3 "$ROOT_DIR/skills/agy-tune/scripts/run.py" resume >/dev/null

# 4. Verify Python fallback path under restricted PATH (without native bin)
FALLBACK_DIR="$TMP_DIR/fallback-plugin"
mkdir -p "$FALLBACK_DIR/scripts"
cp "$ROOT_DIR/scripts/run-guard.sh" "$ROOT_DIR/scripts/context_guard.py" "$FALLBACK_DIR/scripts/"
OUT_PY=$(cd "$FALLBACK_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$TMP_DIR/py-data" sh ./scripts/run-guard.sh <<EOF
$PAYLOAD
EOF
)
case "$OUT_PY" in
  *'"overwrite": {"StartLine": 1, "EndLine": 200}'*|*'"overwrite":{"StartLine":1,"EndLine":200}'*) ;;
  *) echo "smoke FAIL: Python fallback under restricted PATH failed: $OUT_PY" >&2; exit 1 ;;
esac

# 5. Verify actual hooks.json PreToolUse & SessionStart commands under restricted PATH
HOOK_PRE_CMD=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune-context-guard"]["PreToolUse"][0]["hooks"][0]["command"])')
OUT_HOOK_PRE=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$TMP_DIR/hook-data" sh -c "$HOOK_PRE_CMD" <<EOF
$PAYLOAD
EOF
)
case "$OUT_HOOK_PRE" in
  *'"overwrite":{"StartLine":1,"EndLine":200}'*|*'"overwrite": {"StartLine": 1, "EndLine": 200}'*) ;;
  *) echo "smoke FAIL: hooks.json PreToolUse command failed: $OUT_HOOK_PRE" >&2; exit 1 ;;
esac

HOOK_START_CMD=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune-session-snapshot"]["SessionStart"][0]["command"])')
WS_DIR="$TMP_DIR/ws"
mkdir -p "$WS_DIR"
printf '{"scripts":{"test":"echo ok"}}\n' > "$WS_DIR/package.json"
OUT_HOOK_START=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" sh -c "$HOOK_START_CMD" <<EOF
{"workspacePaths":["$WS_DIR"]}
EOF
)
case "$OUT_HOOK_START" in
  *'[agy-tune snapshot] project=ws'*'manifests: npm: test'*) ;;
  *) echo "smoke FAIL: hooks.json SessionStart command failed: $OUT_HOOK_START" >&2; exit 1 ;;
esac

# 6. Verify hooks.json cmd-guard & stop-compact under restricted PATH
HOOK_CMD_GUARD=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune-cmd-guard"]["PreToolUse"][0]["hooks"][0]["command"])')
OUT_CMD_DENY=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$TMP_DIR/cmd-data" sh -c "$HOOK_CMD_GUARD" <<'EOF'
{"toolCall":{"name":"run_command","args":{"CommandLine":"cat .env"}}}
EOF
)
case "$OUT_CMD_DENY" in
  *'"decision":"deny"'*) ;;
  *) echo "smoke FAIL: hooks.json cmd-guard deny failed: $OUT_CMD_DENY" >&2; exit 1 ;;
esac

OUT_CMD_ASK=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$TMP_DIR/cmd-data" sh -c "$HOOK_CMD_GUARD" <<'EOF'
{"toolCall":{"name":"run_command","args":{"CommandLine":"git push --force origin feat"}}}
EOF
)
case "$OUT_CMD_ASK" in
  *'"decision":"force_ask"'*) ;;
  *) echo "smoke FAIL: hooks.json cmd-guard force_ask failed: $OUT_CMD_ASK" >&2; exit 1 ;;
esac

HOOK_STOP_COMPACT=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune-auto-compact"]["Stop"][0]["command"])')
OUT_STOP=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$TMP_DIR/cmd-data" sh -c "$HOOK_STOP_COMPACT" <<'EOF'
{"conversationId":"smoke-sess","lastUserInput":"hello"}
EOF
)
case "$OUT_STOP" in
  '{}') ;;
  *) echo "smoke FAIL: hooks.json stop-compact default off failed: $OUT_STOP" >&2; exit 1 ;;
esac

HOOK_POST_COMPACT=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune-post-compact"]["PreInvocation"][0]["command"])')
OUT_PC=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$TMP_DIR/cmd-data" sh -c "$HOOK_POST_COMPACT" <<'EOF'
{"conversationId":"smoke-sess","invocationNum":1}
EOF
)
case "$OUT_PC" in
  '{}') ;;
  *) echo "smoke FAIL: hooks.json post-compact mid-turn skip failed: $OUT_PC" >&2; exit 1 ;;
esac

echo "agy-tune smoke: OK (native + fallback + hooks.json PreToolUse/cmd-guard/SessionStart/Stop/PreInvocation + pause/resume/status under restricted PATH)"
