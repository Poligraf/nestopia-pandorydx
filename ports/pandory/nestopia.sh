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
# The volume knob: started from here the game would play at full volume. pandory_volume.sh sets the knob's level and
# follows the knob while the game runs (from the game folder, or a shared copy in <card>/pandory/). Without it, as before.
CARD="${GAME_DIR%%/pandory/*}"
set -- ./"$BIN_NAME" "$@"
for VOL in "${GAME_DIR}/pandory_volume.sh" "${CARD}/pandory/pandory_volume.sh"; do
    if [ -f "$VOL" ]; then set -- sh "$VOL" run "$@"; break; fi
done
echo "volume knob: $(od -An -tu1 -j11 -N1 /tmp/pipe1 2>/dev/null | tr -d ' \n'), mixer before: $(amixer cget name='Master Playback Volume' 2>/dev/null | sed -n 's/.*: values=//p')" >> "$LOG"
HOME="$GAME_DIR" \
NESTOPIA_PROFILE=1 \
    "$@" >> "$LOG" 2>&1
EXIT_CODE=$?
echo "${BIN_NAME} exit code: $EXIT_CODE (128 + n: killed by signal n)" >> "$LOG"
unset BIN_NAME GAME_DIR DIR GOV LOG CARD VOL
exit "$EXIT_CODE"
