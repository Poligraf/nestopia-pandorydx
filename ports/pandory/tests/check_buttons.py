#!/usr/bin/env python3
# Host button test (playbook 8.7): every cabinet button is pushed as a real SDL_KEYDOWN/SDL_KEYUP event with the cabinet's
# scancode into the PC build of the front end (-DNESTOPIA_PANDORY_TEST), through the game's own input path, and the state it
# prints ("T" lines) is checked: the pad bits the core is given, the menu, the shortcuts, the quit path (exit code 0).
# Usage: check_buttons.py <nestopia host binary> <test rom> [window WxH]      Exit 0 = all passed. Look for FAIL lines.
import os, re, shutil, subprocess, sys, tempfile

BIN, ROM = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
WIN = sys.argv[3] if len(sys.argv) > 3 else '640x480'
SC = dict(UP=82, DOWN=81, LEFT=80, RIGHT=79, A=4, B=5, C=6, D=7, E=8, F=9, I=12, K=14, L=15, M=16, N=17, O=18, P=19,
          K1=30, K2=31, K9=38, PGUP=75, PGDN=78, HOME=74, END=77)
UP, DOWN, LEFT, RIGHT = 0x10, 0x20, 0x40, 0x80      # the core's Pad bits
PA, PB, SELECT, START = 1, 2, 4, 8
fails = []; passes = [0]

def check(cond, what):
    if cond: passes[0] += 1
    else: fails.append(what); print('FAIL: ' + what)

def run(name, keys, last, rom_arg=True, extra=None):
    """keys: list of (frame, KEYNAME, 'd'|'u'). Returns (T lines, return code, folder)."""
    d = tempfile.mkdtemp(prefix='nst_' + name + '_')
    shutil.copy(BIN, d + '/nestopia'); roms = d + '/roms'; os.makedirs(roms + '/sub')
    shutil.copy(ROM, roms + '/a.nes'); shutil.copy(ROM, roms + '/sub/b.nes')
    env = dict(os.environ, SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy', NESTOPIA_TEST_WINDOW=WIN, NESTOPIA_ROMDIR=roms,
               NESTOPIA_TEST_EXIT=str(last), NESTOPIA_TEST_KEYS=';'.join('%d:%d:%s' % (f, SC[k], u) for f, k, u in sorted(keys)))
    args = ['./nestopia'] + ([roms + '/a.nes'] if rom_arg else [])
    p = subprocess.run(args, cwd=d, env=env, capture_output=True, text=True, timeout=300)
    lines = []
    for l in p.stderr.splitlines():
        m = re.match(r'T f=(\d+) screen=(\w+) pad0=([0-9a-f]+) pad1=([0-9a-f]+) ffwd=(\d) slow=(\d) slot=(\d) menusel=(\d+) sel=(\d+) running=(\d)', l)
        if m:
            f, scr = int(m[1]), m[2]; v = [int(m[i], 16) for i in (3, 4)] + [int(m[i]) for i in range(5, 11)]
            lines.append((f, scr, *v))
    return lines, p, d, p.stderr

FIELDS = dict(pad0=2, pad1=3, ffwd=4, slow=5, slot=6, menusel=7, sel=8, running=9)
def at(lines, f):
    cur = None
    for l in lines:
        if l[0] <= f: cur = l
    return cur
def window(lines, a, b):
    out = [at(lines, a)] + [l for l in lines if a < l[0] <= b]
    return [l for l in out if l]
def seen(lines, a, b, field, val): return any(l[FIELDS[field]] == val for l in window(lines, a, b))

# ---------------------------------------------------------------- 1. every game button, both players
buttons = [  # (key, player, expected pad value, turbo)
    ('UP', 0, UP, 0), ('DOWN', 0, DOWN, 0), ('LEFT', 0, LEFT, 0), ('RIGHT', 0, RIGHT, 0), ('A', 0, PA, 0), ('B', 0, PB, 0),
    ('C', 0, PB, 1), ('D', 0, PA, 1), ('I', 0, SELECT, 0), ('E', 0, SELECT, 0), ('K1', 0, START, 0),
    ('PGUP', 1, UP, 0), ('PGDN', 1, DOWN, 0), ('HOME', 1, LEFT, 0), ('END', 1, RIGHT, 0), ('K', 1, PA, 0), ('L', 1, PB, 0),
    ('M', 1, PB, 1), ('N', 1, PA, 1), ('K9', 1, SELECT, 0), ('O', 1, SELECT, 0), ('K2', 1, START, 0)]
keys = []; STEP = 45
for i, (k, pl, val, turbo) in enumerate(buttons):
    keys += [(40 + i * STEP, k, 'd'), (40 + i * STEP + 28, k, 'u')]
last = 40 + len(buttons) * STEP + 30
lines, p, d, err = run('play', keys, last)
check(p.returncode == 0, 'game run ended with code %d' % p.returncode)
check('T exit: frame limit' in err, 'game run did not end at the frame limit')
for i, (k, pl, val, turbo) in enumerate(buttons):
    f0 = 40 + i * STEP; field = 'pad%d' % pl; other = 'pad%d' % (1 - pl)
    w = window(lines, f0 + 14, f0 + 27)
    vals = {l[FIELDS[field]] for l in w}
    if turbo: check(val in vals and vals <= {0, val}, '%s (player %d turbo): pad %s seen %s, wanted bit %x' % (k, pl + 1, field, sorted(vals), val))
    elif k in ('K1', 'K2'): check(val in vals and vals <= {0, val}, '%s (player %d Start): pad %s seen %s, wanted %x' % (k, pl + 1, field, sorted(vals), val))
    else: check(vals == {val}, '%s (player %d): pad %s seen %s, wanted exactly %x' % (k, pl + 1, field, sorted(vals), val))
    check(all(l[FIELDS[other]] == 0 for l in w), '%s: the other player\'s pad changed' % k)
    a = at(lines, f0 + 38)
    check(a and a[FIELDS[field]] == 0, '%s: pad not released after key-up' % k)
check(all(l[1] == 'play' for l in lines if l[0] > 25), 'a game button changed the screen')
# buttons the game has no use for stay unmapped: P (player 2's button 6) does nothing
lines2, p2, d2, err2 = run('unmapped', [(40, 'P', 'd'), (80, 'P', 'u')], 120)
check(all(l[2] == 0 and l[3] == 0 and l[4] == 0 and l[5] == 0 and l[1] == 'play' for l in lines2 if l[0] > 20),
      'P (an unmapped button) did something')

# ---------------------------------------------------------------- 2. shortcuts in the game
keys = [(40, 'E', 'd'), (80, 'E', 'u'), (100, 'F', 'd'), (140, 'F', 'u'),
        (160, 'I', 'd'), (165, 'D', 'd'), (170, 'D', 'u'), (200, 'D', 'd'), (205, 'D', 'u'), (240, 'I', 'u'),  # Select+D twice: slow on, off
        (260, 'I', 'd'), (265, 'F', 'd'), (270, 'F', 'u'), (275, 'E', 'd'), (280, 'E', 'u'), (300, 'I', 'u')]  # Select+F saves, Select+E loads
# Select+D pressed twice, the second time needs the first to have registered
lines, p, d, err = run('short', keys, 340)
check(seen(lines, 120, 139, 'ffwd', 1) and at(lines, 150)[FIELDS['ffwd']] == 0, 'F (hold) is not fast forward')
check(at(lines, 190)[FIELDS['slow']] == 1, 'Select+D did not switch slow motion on')
check(at(lines, 230)[FIELDS['slow']] == 0, 'Select+D (second time) did not switch slow motion off')
check(not seen(lines, 262, 299, 'ffwd', 1), 'Select+F also started fast forward')
saved = [f for f in os.listdir(d + '/saves') if re.search(r'\.s\d$', f)] if os.path.isdir(d + '/saves') else []
check(len(saved) == 1 and os.path.getsize(d + '/saves/' + saved[0]) > 1000, 'Select+F did not write a save state: %s' % saved)

# the first Start key of a chord must never reach the game (counted on the emulator thread, so no frame can fall between samples)
for name, order in (('chord12', (('K1', 30), ('K2', 33))), ('chord21', (('K2', 30), ('K1', 33)))):
    keys = [(order[0][1], order[0][0], 'd'), (order[1][1], order[1][0], 'd'), (60, 'K1', 'u'), (61, 'K2', 'u')]
    lines, p, d, err = run(name, keys, 120)
    m = re.search(r'T startframes=(\d+),(\d+)', err)
    check(m and (m[1], m[2]) == ('0', '0'), '%s: Start reached the core for %s frames before the menu opened' % (name, m and m.groups()))
    check(at(lines, 100)[1] == 'menu', '%s: the menu did not open' % name)

# Select is button 5 (E): Select+F saves, Select+C loads, Select+D slow motion, and F is not fast forward while Select is held
keys = [(40, 'E', 'd'), (50, 'F', 'd'), (55, 'F', 'u'), (60, 'E', 'u'),            # E + F: save
        (80, 'E', 'd'), (90, 'C', 'd'), (95, 'C', 'u'), (100, 'E', 'u'),            # E + C: load
        (120, 'E', 'd'), (130, 'D', 'd'), (135, 'D', 'u'), (140, 'E', 'u'),         # E + D: slow motion on
        (160, 'E', 'd'), (170, 'D', 'd'), (175, 'D', 'u'), (180, 'E', 'u'),         # and off
        (200, 'F', 'd'), (240, 'F', 'u')]                                           # F alone: fast forward
lines, p, d, err = run('selectE', keys, 260)
check(re.search(r'T osd: State 1 saved', err) is not None, 'Select (E) + F did not save the state')
check(re.search(r'T osd: State 1 loaded', err) is not None, 'Select (E) + C did not load the state')
check(at(lines, 150)[FIELDS['slow']] == 1 and at(lines, 190)[FIELDS['slow']] == 0, 'Select (E) + D did not switch slow motion on and off')
check(not seen(lines, 40, 195, 'ffwd', 1), 'F started fast forward while Select (E) was held')
check(seen(lines, 210, 239, 'ffwd', 1), 'F alone is not fast forward')

# ---------------------------------------------------------------- 3. menu: open/close with Start+Start (both orders), navigation, both players
keys = [(30, 'K1', 'd'), (33, 'K2', 'd'), (70, 'K1', 'u'), (71, 'K2', 'u'),                         # open (1 then 2)
        (90, 'DOWN', 'd'), (91, 'DOWN', 'u'), (100, 'UP', 'd'), (101, 'UP', 'u'),
        (110, 'PGDN', 'd'), (111, 'PGDN', 'u'), (120, 'PGUP', 'd'), (121, 'PGUP', 'u'),
        (130, 'B', 'd'), (131, 'B', 'u'),                                                             # B = back, closes
        (160, 'K2', 'd'), (163, 'K1', 'd'), (200, 'K2', 'u'), (201, 'K1', 'u'),                      # open (2 then 1)
        (220, 'L', 'd'), (221, 'L', 'u'),                                                             # P2 B = back
        (250, 'K1', 'd'), (253, 'K2', 'd'), (280, 'K1', 'u'), (281, 'K2', 'u'),                      # open
        (300, 'A', 'd'), (301, 'A', 'u'),                                                             # item 0 Resume (A) closes
        (330, 'K1', 'd'), (333, 'K2', 'd'), (360, 'K1', 'u'), (361, 'K2', 'u'),                      # open
        (380, 'K1', 'd'), (383, 'K2', 'd'), (410, 'K1', 'u'), (411, 'K2', 'u'),                      # and close with the chord again
        (440, 'K2', 'd'), (443, 'K1', 'd'), (470, 'K2', 'u'), (471, 'K1', 'u')]                      # open again for the items
t = 490
for _ in range(4): keys += [(t, 'DOWN', 'd'), (t + 1, 'DOWN', 'u')]; t += 10                         # to item 4 (state slot)
keys += [(t, 'A', 'd'), (t + 1, 'A', 'u')]; t += 10                                                  # slot 1
keys += [(t, 'K', 'd'), (t + 1, 'K', 'u')]; t += 10                                                  # P2 A: slot 2
keys += [(t, 'DOWN', 'd'), (t + 1, 'DOWN', 'u')]; t += 10                                            # item 5 slow motion
keys += [(t, 'A', 'd'), (t + 1, 'A', 'u')]; t += 10                                                  # on
keys += [(t, 'A', 'd'), (t + 1, 'A', 'u')]; t += 10                                                  # off
for _ in range(3): keys += [(t, 'DOWN', 'd'), (t + 1, 'DOWN', 'u')]; t += 10                         # item 8 Quit
keys += [(t, 'A', 'd'), (t + 1, 'A', 'u')]
T_QUIT = t
lines, p, d, err = run('menu', keys, T_QUIT + 200)
def scr(f): return at(lines, f)[1]
check(scr(20) == 'play' and scr(60) == 'menu', 'Start 1 then 2 did not open the menu')
check(not seen(lines, 25, 75, 'pad0', START) and not seen(lines, 25, 75, 'pad0', START | PA), 'the first Start key reached the game before the chord')
check(at(lines, 95)[FIELDS['menusel']] == 1, 'Down in the menu did not move to item 1')
check(at(lines, 105)[FIELDS['menusel']] == 0, 'Up in the menu did not move back to item 0')
check(at(lines, 115)[FIELDS['menusel']] == 1, 'Page Down (player 2) did not move down')
check(at(lines, 125)[FIELDS['menusel']] == 0, 'Page Up (player 2) did not move up')
check(scr(140) == 'play', 'B did not close the menu')
check(scr(190) == 'menu', 'Start 2 then 1 did not open the menu')
check(scr(230) == 'play', 'player 2 B (L) did not close the menu')
check(scr(270) == 'menu', 'the menu did not open the third time')
check(scr(310) == 'play', 'A on Resume did not close the menu')
check(scr(370) == 'menu' and scr(400) == 'play', 'the chord did not close the menu again')
check(not seen(lines, 372, 440, 'pad0', START) and not seen(lines, 372, 440, 'pad1', START), 'Start reached the game when the menu closed')
check(scr(480) == 'menu', 'the menu did not open for the items')
check(at(lines, T_QUIT - 5)[FIELDS['menusel']] == 8, 'Down did not reach the Quit item')
check(seen(lines, 490, T_QUIT, 'slot', 1) and seen(lines, 490, T_QUIT, 'slot', 2), 'State slot: A and P2 A did not step the slot')
check(seen(lines, 490, T_QUIT, 'slow', 1) and at(lines, T_QUIT - 12)[FIELDS['slow']] == 0, 'Slow motion item did not toggle on and off')
check('T exit: game quit' in err and p.returncode == 0, 'Quit from the menu did not end the game with code 0 (code %d)' % p.returncode)

# ---------------------------------------------------------------- 4. browser: choose with A, back with B, folders, then play and leave
keys = [(30, 'A', 'd'), (31, 'A', 'u'),                                                # A on sub/ goes in (list: Quit, .., b.nes)
        (50, 'B', 'd'), (51, 'B', 'u'),                                                # B = back out of the folder
        (60, 'DOWN', 'd'), (61, 'DOWN', 'u'),                                          # onto a.nes
        (70, 'K', 'd'), (71, 'K', 'u'),                                                # P2 A starts it
        (110, 'K1', 'd'), (113, 'K2', 'd'), (140, 'K1', 'u'), (141, 'K2', 'u'),        # menu from the game
        (160, 'DOWN', 'd'), (161, 'DOWN', 'u'), (170, 'DOWN', 'd'), (171, 'DOWN', 'u'), (180, 'DOWN', 'd'), (181, 'DOWN', 'u'),
        (190, 'DOWN', 'd'), (191, 'DOWN', 'u'), (200, 'DOWN', 'd'), (201, 'DOWN', 'u'), (210, 'DOWN', 'd'), (211, 'DOWN', 'u'),
        (220, 'DOWN', 'd'), (221, 'DOWN', 'u'),                                        # item 7: choose another game
        (230, 'A', 'd'), (231, 'A', 'u'),
        (250, 'HOME', 'd'), (251, 'HOME', 'u'), (260, 'A', 'd'), (261, 'A', 'u')]      # the list's Quit entry leaves the program
lines, p, d, err = run('browser', keys, 400, rom_arg=False)
check(scr(10) == 'browser' and at(lines, 10)[FIELDS['sel']] == 1, 'the game list did not open on its first game or folder')
check(at(lines, 40)[FIELDS['sel']] == 2, 'A on a folder did not open it')
check(at(lines, 55)[FIELDS['sel']] == 1 and scr(55) == 'browser', 'B in a folder did not go back to the list above')
check(at(lines, 65)[FIELDS['sel']] == 2, 'Down in the game list did not move')
check(scr(100) == 'play', 'A (player 2) did not start the game from the list')
check(scr(150) == 'menu', 'the menu did not open from the game')
check(scr(240) == 'browser', 'the menu item "Choose another game" did not return to the list')
check('T exit: game quit' in err and p.returncode == 0, 'the list\'s Quit entry did not end the program with code 0 (code %d)' % p.returncode)

print('%d checks passed, %d failed' % (passes[0], len(fails)))
sys.exit(1 if fails else 0)
