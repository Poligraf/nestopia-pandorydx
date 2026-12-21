#!/bin/sh
# Host-native playability test (playbook 8.7), about 2 minutes. Builds the front end for the PC with -DNESTOPIA_PANDORY_TEST,
# runs check_buttons.py (every cabinet button through the game's own input path), then eight mutants that must FAIL.
# Needs: cmake, ninja, g++, SDL2 and zlib development files, python3 (no packages). Usage: sh buttons_test.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd); SRC=$(cd "$HERE/../../.." && pwd); B=${NESTOPIA_TEST_BUILD:-/tmp/nestopia-host-test}
mkdir -p "$B"
cmake -S "$SRC" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="-DNESTOPIA_PANDORY_TEST" >"$B/cmake.log" 2>&1 || { cat "$B/cmake.log"; exit 1; }
cmake --build "$B" >"$B/build.log" 2>&1 || { tail -20 "$B/build.log"; exit 1; }
python3 -I "$HERE/make_test_rom.py" "$B/test.nes"
echo "== the real build"
python3 -I "$HERE/check_buttons.py" "$B/nestopia" "$B/test.nes"
mutant() {  # name, file (relative to ports/pandory), sed expression
    NAME=$1; FILE=$2; EXPR=$3
    rm -rf "$B/m_$NAME"; mkdir -p "$B/m_$NAME/ports"; cp -r "$SRC/ports/pandory" "$B/m_$NAME/ports/"
    sed -i "$EXPR" "$B/m_$NAME/ports/pandory/$FILE"
    if cmp -s "$SRC/ports/pandory/$FILE" "$B/m_$NAME/ports/pandory/$FILE"; then echo "MUTANT $NAME: the sed changed nothing"; exit 1; fi
    g++ -std=c++14 -O1 -DNESTOPIA_PANDORY_TEST -DNST_NO_ZLIB -I"$SRC" -I/usr/include/SDL2 "$B/m_$NAME/ports/pandory/main.cpp" \
        "$B/libnstcore.a" -lSDL2 -lz -lpthread -o "$B/m_$NAME/nestopia" 2>"$B/m_$NAME/cc.log" || { tail "$B/m_$NAME/cc.log"; exit 1; }
    echo "== mutant $NAME: $4"
    if python3 -I "$HERE/check_buttons.py" "$B/m_$NAME/nestopia" "$B/test.nes" >"$B/m_$NAME/out.txt" 2>&1; then
        echo "MUTANT $NAME SURVIVED: the test cannot fail"; cat "$B/m_$NAME/out.txt"; exit 1
    fi
    grep -E "^FAIL" "$B/m_$NAME/out.txt" | head -3
}
mutant bToA main.cpp 's/if (ks\[SDL_SCANCODE_B\]) r0 |= RB_B;/if (ks[SDL_SCANCODE_B]) r0 |= RB_A;/' "player 1 B reads as A"
mutant noL main.cpp '/if (ks\[SDL_SCANCODE_L\]) r1 |= RB_B;/d' "player 2 B unmapped"
mutant noBack main.cpp 's/bool back = (sc == SDL_SCANCODE_B || sc == SDL_SCANCODE_L)/bool back = (sc == SDL_SCANCODE_L)/' "B no longer closes the menu"
mutant noQuit main.cpp 's/case 8: quit = true; break;/case 8: break;/' "the menu's Quit does nothing"
mutant noHold startfilter.h 's/kHoldBack = 5;/kHoldBack = 0;/' "Start is not held back"
mutant turboD main.cpp 's/if (ks\[SDL_SCANCODE_D\]) r0 |= RB_TA;/if (ks[SDL_SCANCODE_D]) r0 |= RB_TB;/' "button 4 back to turbo B"
mutant turboC main.cpp 's/if (ks\[SDL_SCANCODE_C\]) r0 |= RB_TB;/if (ks[SDL_SCANCODE_C]) r0 |= RB_TA;/' "button 3 back to turbo A"
mutant noSelE main.cpp 's/if (ks\[SDL_SCANCODE_I\] || ks\[SDL_SCANCODE_E\]) r0 |= RB_SELECT;/if (ks[SDL_SCANCODE_I]) r0 |= RB_SELECT;/' "button 5 is not Select"
echo "BUTTON TEST OK: the real build passed and all eight mutants failed"
