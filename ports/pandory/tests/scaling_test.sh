#!/bin/sh
# Picture test for the screen sizes (CLAUDE.md 5.3): a PC build with a window of each exact size and a screenshot of what
# the renderer drew. Whole-number scale: every source pixel must be an exact n x n block, centred, black borders.
# Usage: sh scaling_test.sh   (needs the build of buttons_test.sh, or builds it)
set -e
HERE=$(cd "$(dirname "$0")" && pwd); SRC=$(cd "$HERE/../../.." && pwd); B=${NESTOPIA_TEST_BUILD:-/tmp/nestopia-host-test}
if [ ! -x "$B/nestopia" ]; then
    mkdir -p "$B"; cmake -S "$SRC" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="-DNESTOPIA_PANDORY_TEST" >/dev/null && cmake --build "$B" >/dev/null
fi
python3 -I "$HERE/make_test_rom.py" "$B/test.nes"
shot() {  # window size, scale switch ("" = the default), expected factor
    W=$1; SW=$2; N=$3; D=$(mktemp -d "$B/scale.XXXXXX"); cp "$B/nestopia" "$B/test.nes" "$D/"
    ( cd "$D" && SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy NESTOPIA_TEST_WINDOW=$W NESTOPIA_SCALE=$SW NESTOPIA_TEST_EXIT=130 \
        NESTOPIA_TEST_SHOT=120:"$D/shot.ppm" ./nestopia test.nes >log.txt 2>&1 )
    echo "$W ${SW:-default}: $(grep '^display:' "$D/log.txt")"
    if [ "$N" = fit ]; then grep -q 'display:.* fit ' "$D/log.txt" || { echo "FAIL: $W should be a fit"; exit 1; }
    else python3 -I "$HERE/check_scaling.py" "$D/shot.ppm" "$N" || exit 1; fi
}
shot 640x480 "" fit          # the device's screen: the pixel-correct fit stays the default
shot 640x480 integer 2       # whole-number choice on the device's screen: 512x448
shot 1280x720 "" 3           # 768x672
shot 1024x600 "" 2           # bonus: 512x448
shot 384x224 "" 1            # bonus: exact
shot 336x240 "" 1            # bonus: 256x224 fits at 1x
echo "== mutant: a fit at 1280x720 must fail the whole-number check"
D=$(mktemp -d "$B/scale.XXXXXX"); cp "$B/nestopia" "$B/test.nes" "$D/"
( cd "$D" && SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy NESTOPIA_TEST_WINDOW=1280x720 NESTOPIA_SCALE=fit NESTOPIA_TEST_EXIT=130 NESTOPIA_TEST_SHOT=120:"$D/shot.ppm" ./nestopia test.nes >log.txt 2>&1 )
if python3 -I "$HERE/check_scaling.py" "$D/shot.ppm" 3 >/dev/null 2>&1; then echo "MUTANT SURVIVED: the picture check cannot fail"; exit 1; fi
echo "mutant failed the check, as it must"
echo "SCALING TEST OK"
