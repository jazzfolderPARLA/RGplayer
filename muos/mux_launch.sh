#!/bin/sh
# HELP: RGplayer MIDI Piano Synth
# ICON: rgplayer
# GRID: RGplayer

. /opt/muos/script/var/func.sh

APP_DIR="$(cd "$(dirname "$0")" && pwd)"
APP_BIN="rgplayer"

SETUP_APP "$APP_BIN" ""
SETUP_STAGE_OVERLAY

export HOME="$APP_DIR"
export XDG_CONFIG_HOME="$APP_DIR"
export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$APP_DIR/libs"

cd "$APP_DIR" || exit 1
"$APP_DIR/$APP_BIN" > "$APP_DIR/rgplayer.log" 2>&1
