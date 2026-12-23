#!/bin/sh
# HELP: RGplayer MIDI Piano Synth
# ICON: rgplayer
# GRID: RGplayer

. /opt/muos/script/var/func.sh

APP_DIR="$(cd "$(dirname "$0")" && pwd)"
APP_BIN="rgplayer"

SETUP_APP "$APP_BIN" ""
SETUP_STAGE_OVERLAY

if [ -d "$APP_DIR/kmod" ]; then
    for mod in snd-hwdep.ko snd-usbmidi-lib.ko snd-usb-audio.ko; do
        [ -f "$APP_DIR/kmod/$mod" ] && insmod -f "$APP_DIR/kmod/$mod" 2>/dev/null || true
    done
fi

GOV_FILE="/sys/devices/system/cpu/cpufreq/policy0/scaling_governor"
OLD_GOV=""
if [ -f "$GOV_FILE" ]; then
    OLD_GOV=$(cat "$GOV_FILE" 2>/dev/null)
    echo performance > "$GOV_FILE" 2>/dev/null || true
fi

export HOME="$APP_DIR"
export XDG_CONFIG_HOME="$APP_DIR"
export PIPEWIRE_LATENCY="256/48000"

cd "$APP_DIR" || exit 1
"$APP_DIR/$APP_BIN" > "$APP_DIR/rgplayer.log" 2>&1

[ -n "$OLD_GOV" ] && [ -f "$GOV_FILE" ] && echo "$OLD_GOV" > "$GOV_FILE" 2>/dev/null || true
