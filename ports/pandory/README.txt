NESTOPIA for the Pandory DX
===========================
Nestopia is an accurate NES / Famicom emulator (core by Martin Freij, maintained as Nestopia JG). This is a port with its own small front end. Built from Nestopia JG release 2.0.0
(https://gitlab.com/jgemu/nestopia, tag 2.0.0, source archive nestopia-2_0_0.zip).

GAMES
  Put your games in  <card>/roms_fc/   (.nes .fds .unf .unif, or a .zip holding one of them). Sub-folders work.
  Start "nestopia" from the front end: the game list opens in roms_fc. Choose a game with A.
  Disk System games also need  <card>/pandory/nestopia/bios/disksys.rom  (not included).

CONTROLS (the cabinet)
  Player 1: arrows, A = NES A, B = NES B, C = turbo B, D = turbo A, 1 = Start, E (button 5) or I = Select
  Player 2: PageUp/PageDown/Home/End, K = A, L = B, M = turbo B, N = turbo A, 2 = Start, O (button 5) or 9 = Select
  1 + 2 pressed together: the menu (Resume, Reset, Save/Load state, State slot, Slow motion, Picture, other game, Quit)
  In lists and menus: arrows move, A (or K) chooses, B (or L) goes back.

SHORTCUTS IN THE GAME
  F (hold)         fast forward (3x)
  Select + F       save state (to the current slot)
  Select + C       load state (button 3; with the Select key I, Select + E also loads)
  Select + D       slow motion on / off (half speed)
  The menu does all of this too, and chooses the state slot (1 to 4).
  Sound is off while fast forwarding or in slow motion. Every picture is drawn (no frame skip). Player 2's P (button 6) does nothing.

FILES
  saves/<game>.sav       battery saves (written when the game is left)
  saves/<game>.s1 .. s4  save states
  nestopia.log           log with the frame timing line (create an empty file named "nolog" here to stop it)
  Delete the saves/ files of a game to reset it.

SWITCHES (set in the launcher)
  NESTOPIA_PROFILE=1     frame timing in the log (set in this test build)
  NESTOPIA_FILTER=0      sharp (nearest) scaling instead of smooth (fit mode only)
  NESTOPIA_SCALE=integer|fit|stretch   picture size: integer = whole-number factor (2x = 512x448 on 640x480), fit = pixel-correct 8:7,
                         stretch = 4:3 over the whole screen. Default: fit on 640x480, integer on other screens.
  NESTOPIA_ROMDIR=<dir>  another game folder

SCREEN SIZES
  640x480 (the cabinet's screen): the picture is scaled by the GPU to the pixel-correct 8:7 shape (smooth).
  1280x720: whole-number 3x (768x672), sharp. 1024x600 (2x), 384x224 and 336x240 (1x) also come out clean in a PC build.
  The menu's "Picture" entry switches to 4:3 over the whole screen. The log's "display:" line says what was chosen.

SOUND AND VOLUME
  The launcher uses the box's own sound card ("internal"); the volume is the system volume (the knob). The game adds no cut.
  The log's "audio:" lines say which card was opened and who held it.

TESTED
  Every cabinet button of both players, the menu, the shortcuts, the game list and the quit paths were pushed as real key events
  through the game in a PC build (96 checks; five deliberate bugs make the test fail). Not tested on the device yet.

Licence: GNU GPL v2 or later (LICENSE.txt, licenses/). Built with Linaro GCC 6.3.1 against
SDL 2.0.7.
