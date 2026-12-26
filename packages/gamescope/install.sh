#!/usr/bin/env bash
set -euo pipefail
: "${RDIR:?RDIR not set}"
: "${ROOT_DIR:?ROOT_DIR not set}"
. "$ROOT_DIR/scripts/common.sh" 2>/dev/null || {
  log(){ echo "$*"; }; ok(){ :; }; warn(){ echo "WARN: $*" >&2; }; die(){ echo "$*" >&2; exit 1; }
}

gs="${GAMESCOPE_OUT:-$ROOT_DIR/packages/gamescope/out}"


# gamescope 本体（由 packages/gamescope/build.sh 产出）
  if [[ -x "$gs/usr/bin/gamescope" ]]; then
    cp -a "$gs/usr/." "$RDIR/usr/"
    log "installed gamescope from $gs"
  else
    die "no gamescope build at $gs — run make packages (gamescope) first"
  fi

  # 会话壳 + wayland-session 描述
  cp -a "$ROOT_DIR/packages/gamescope/session/usr/." "$RDIR/usr/"
  chmod 0755 "$RDIR/usr/bin/gamescope-session-plus" "$RDIR/usr/bin/export-gpu" 2>/dev/null || true
  chmod 0755 "$RDIR/usr/share/gamescope-session-plus/gamescope-session-plus" 2>/dev/null || true
