#!/bin/sh
# Zero-fork, zero-Python skill entrypoint: dispatches directly to native bin/agy-tune.
set -eu
case "$0" in */*) D=${0%/*} ;; *) D=. ;; esac
ROOT=${D%/skills/agy-tune/scripts}
[ "$ROOT" != "$D" ] && [ -d "$ROOT/scripts" ] || ROOT="${AGY_HOME:-$HOME/.gemini}/config/plugins/agy-tune"
CMD="${1:-}"
[ -n "$CMD" ] && [ "$CMD" != "-h" ] && [ "$CMD" != "--help" ] || {
  echo "Usage: run.sh <check|doctor|audit|status|pause|resume|ledger|bench|compact|ssd-audit> [args...]" >&2; exit 0; }
shift
case "$CMD" in
  check|doctor|audit|status|pause|resume|ledger)
    [ -x "$ROOT/bin/agy-tune" ] && exec "$ROOT/bin/agy-tune" "$CMD" "$@"
    exec python3 "$ROOT/scripts/fallback.py" "$CMD" "$@" ;;
  bench)     exec python3 "$ROOT/scripts/bench.py" "$@" ;;
  compact)   exec python3 "$ROOT/scripts/auto_compact.py" "$@" ;;
  ssd-audit) exec python3 "$ROOT/scripts/ssd_audit.py" "$@" ;;
  *) echo "agy-tune: unknown command '$CMD'" >&2; exit 2 ;;
esac
