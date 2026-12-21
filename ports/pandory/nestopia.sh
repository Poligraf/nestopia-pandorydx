#!/bin/sh
# Nestopia launcher for Pandory DX. Lives in <card>/roms_pandory/scripts/; the game is in <card>/pandory/nestopia/.
# With no argument the game list opens in <card>/roms_fc. A ROM path given as the first argument starts that game.
BIN_NAME="nestopia"
GAME_DIR=""
for DIR in \
    "/media/usb0/pandory/nestopia" \
    "/media/sdcard/pandory/nestopia" \
    "/mnt/sdcard/pandory/nestopia" \
    "/media/mmcblk1p1/pandory/nestopia"
do
    if [ -x "${DIR}/${BIN_NAME}" ]; then GAME_DIR="$DIR"; break; fi
done
if [ -z "$GAME_DIR" ]; then echo "ERROR: Could not find ${BIN_NAME}" >&2; exit 1; fi
cd "$GAME_DIR" || exit 1
for GOV in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    echo performance > "$GOV" 2>/dev/null
done
# Test build: the log (with the frame timing line) is written to nestopia.log in the game folder.
# An empty file named "nolog" in the game folder turns it off.
if [ -e "${GAME_DIR}/nolog" ]; then LOG=/dev/null; else LOG="${GAME_DIR}/nestopia.log"; fi
echo "governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null)" > "$LOG"
echo "stack limit: $(ulimit -s), $(grep -E 'MemAvailable|MemFree' /proc/meminfo 2>/dev/null | head -1)" >> "$LOG"
# Sound: the stock sound setup first, then the stock card. SDL's "default" PCM can be busy ("Device or resource busy",
# no sound at all); the device's SDL honours AUDIODEV. The volume is the mixer's own (the knob); the game adds no cut.
[ -x /usr/bin/av_config_hp.sh ] && /usr/bin/av_config_hp.sh --set-playback internal >/dev/null 2>&1
amixer cset name='Playback Path' 'HP' >/dev/null 2>&1
AUDIODEV=internal; export AUDIODEV
HOLD=""
for P in $(fuser /dev/snd/pcmC*p 2>/dev/null); do   # BusyBox fuser has no -v
    case "$P" in *[!0-9]*) continue;; esac
    HOLD="$HOLD $P($(cat /proc/$P/comm 2>/dev/null))"
done
echo "audio: /tmp/alsa_device.cfg = $(cat /tmp/alsa_device.cfg 2>/dev/null), AUDIODEV=$AUDIODEV, card held by:${HOLD:- nobody}" >> "$LOG"
echo "volume: mixer at $(amixer cget name='Master Playback Volume' 2>/dev/null | sed -n 's/.*: values=//p')" >> "$LOG"
set -- ./"$BIN_NAME" "$@"
# NESTOPIA_SCALE=integer|fit|stretch picks the picture size (default: fit on 640x480, whole-number factor on other screens).
HOME="$GAME_DIR" \
NESTOPIA_PROFILE=1 \
    "$@" >> "$LOG" 2>&1
EXIT_CODE=$?
echo "${BIN_NAME} exit code: $EXIT_CODE (128 + n: killed by signal n)" >> "$LOG"
unset BIN_NAME GAME_DIR DIR GOV LOG HOLD P
exit "$EXIT_CODE"
