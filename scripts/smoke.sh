#!/bin/sh
# Isolated smoke test simulating a restricted Antigravity Desktop PATH (/usr/bin:/bin).
set -eu

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
TMP_DIR=$(mktemp -d)
trap 'rm -rf "$TMP_DIR"' EXIT

DATA_DIR="$TMP_DIR/data"
BIG_FILE="$TMP_DIR/big.txt"
python3 -c 'import sys; open(sys.argv[1],"w").writelines(f"line {i}\n" for i in range(1,321))' "$BIG_FILE"

PAYLOAD="{\"conversationId\":\"smoke-sess\",\"toolCall\":{\"name\":\"read_file\",\"args\":{\"Path\":\"$BIG_FILE\"}}}"
RESTRICTED_PATH="/usr/bin:/bin"

# 1. hooks.json PreToolUse read_file clamp under restricted PATH
HOOK_PRE=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune"]["PreToolUse"][0]["hooks"][0]["command"])')
OUT1=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh -c "$HOOK_PRE" <<EOF
$PAYLOAD
EOF
)
case "$OUT1" in *'"overwrite":{"StartLine":1,"EndLine":200}'*) ;; *) echo "smoke FAIL clamp: $OUT1" >&2; exit 1 ;; esac

# 2. Zero-Python skill run.sh status + pause + resume + check
ST=$(env AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh "$ROOT_DIR/skills/agy-tune/scripts/run.sh" status --json)
case "$ST" in *'"clamp": 1'*) ;; *) echo "smoke FAIL status: $ST" >&2; exit 1 ;; esac

env AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh "$ROOT_DIR/skills/agy-tune/scripts/run.sh" pause >/dev/null
OUT_P=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh -c "$HOOK_PRE" <<EOF
$PAYLOAD
EOF
)
[ "$OUT_P" = '{"decision":"allow"}' ] || { echo "smoke FAIL paused: $OUT_P" >&2; exit 1; }
env AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh "$ROOT_DIR/skills/agy-tune/scripts/run.sh" resume >/dev/null

# 3. hooks.json SessionStart strict protojson injectSteps contract
HOOK_SS=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune"]["SessionStart"][0]["command"])')
WS_DIR="$TMP_DIR/ws"; mkdir -p "$WS_DIR"; printf '{"scripts":{"test":"echo ok"}}\n' > "$WS_DIR/package.json"
OUT_SS=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" sh -c "$HOOK_SS" <<EOF
{"workspacePaths":["$WS_DIR"]}
EOF
)
case "$OUT_SS" in '{"injectSteps":[{"systemMessage":{"systemMessage":"'*'[agy-tune snapshot] project=ws'*'manifests: npm: test'*) ;; *) echo "smoke FAIL SessionStart: $OUT_SS" >&2; exit 1 ;; esac

# 4. hooks.json cmd-guard & post-compact
HOOK_CMD=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune"]["PreToolUse"][1]["hooks"][0]["command"])')
OUT_DENY=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh -c "$HOOK_CMD" <<'EOF'
{"toolCall":{"name":"run_command","args":{"CommandLine":"cat .env"}}}
EOF
)
case "$OUT_DENY" in *'"decision":"deny"'*) ;; *) echo "smoke FAIL cmd-guard: $OUT_DENY" >&2; exit 1 ;; esac

HOOK_PC=$(python3 -c 'import json; d=json.load(open("'"$ROOT_DIR"'/hooks.json")); print(d["agy-tune"]["PreInvocation"][0]["command"])')
OUT_PC=$(cd "$ROOT_DIR" && env -i PATH="$RESTRICTED_PATH" AGY_CONTEXT_GUARD_DATA_DIR="$DATA_DIR" sh -c "$HOOK_PC" <<'EOF'
{"conversationId":"smoke-sess","invocationNum":1}
EOF
)
[ "$OUT_PC" = '{}' ] || { echo "smoke FAIL post-compact: $OUT_PC" >&2; exit 1; }

# 5. fallback.py works when native binary absent
OUT_FB=$(env AGY_CONTEXT_GUARD_DATA_DIR="$TMP_DIR/fb" python3 "$ROOT_DIR/scripts/fallback.py" guard <<EOF
$PAYLOAD
EOF
)
case "$OUT_FB" in *'"overwrite": {"StartLine": 1, "EndLine": 200}'*|*'"overwrite":{"StartLine":1,"EndLine":200}'*) ;; *) echo "smoke FAIL fallback: $OUT_FB" >&2; exit 1 ;; esac

echo "agy-tune smoke: OK (native + fallback + hooks.json + run.sh under restricted PATH)"
