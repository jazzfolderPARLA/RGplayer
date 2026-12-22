#!/bin/sh
# HELP: RGplayer MIDI Piano Synth
# ICON: rgplayer
# GRID: RGplayer

. /opt/muos/script/var/func.sh

APP_DIR="$(cd "$(dirname "$0")" && pwd)"
APP_BIN="rgplayer"

SETUP_APP "$APP_BIN" ""
SETUP_STAGE_OVERLAY

# Cargar drivers USB-MIDI si se incluyeron en el paquete
if [ -d "$APP_DIR/kmod" ]; then
    for mod in snd-hwdep.ko snd-usbmidi-lib.ko snd-usb-audio.ko; do
        [ -f "$APP_DIR/kmod/$mod" ] && insmod -f "$APP_DIR/kmod/$mod" 2>/dev/null || true
    done
fi

export HOME="$APP_DIR"
export XDG_CONFIG_HOME="$APP_DIR"
export PIPEWIRE_LATENCY="256/48000"
export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$APP_DIR/libs"

cd "$APP_DIR" || exit 1
"$APP_DIR/$APP_BIN" > "$APP_DIR/rgplayer.log" 2>&1
