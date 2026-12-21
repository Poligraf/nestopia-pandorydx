// SPDX-License-Identifier: GPL-2.0-or-later
// Nestopia for the Pandory DX (RK3128, 4 x Cortex-A7, SDL 2.0.7, 640x480, a cabinet with keyboard-style buttons).
//
// A small SDL2 front end for the Nestopia JG core in src/ (release 2.0.0, https://gitlab.com/jgemu/nestopia). It replaces
// jg.cpp, which needs The Jolly Good API and its own front end. See ports/pandory/README.md.
//
// Threads:
//   main      window, renderer, GL context (never released: playbook 6.2), events, texture upload and present, menus
//   emulator  the core (Execute), audio ring writer, rewind / fast forward / slowdown pacing, save states
//   audio     SDL's callback thread; it only drains a ring buffer
// The emulator thread hands finished pictures to the main thread through a triple buffer, so the upload, the present
// and the GPU's wait run in parallel with the next frame's emulation.
#include <SDL.h>

#include <atomic>
#include <algorithm>
#include <deque>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#if defined(__linux__)
#include <ucontext.h>
#endif

#include "src/api/NstApiCartridge.hpp"
#include "src/api/NstApiEmulator.hpp"
#include "src/api/NstApiFds.hpp"
#include "src/api/NstApiInput.hpp"
#include "src/api/NstApiMachine.hpp"
#include "src/api/NstApiSound.hpp"
#include "src/api/NstApiUser.hpp"
#include "src/api/NstApiVideo.hpp"

#include "nesfont.h"
#include "startfilter.h"

#ifndef SDL_PIXELFORMAT_XRGB8888 // SDL 2.0.7 has the same format under another name (playbook 6.1)
#define SDL_PIXELFORMAT_XRGB8888 SDL_PIXELFORMAT_RGB888
#endif

using namespace Nes::Api;

namespace {

const int kRate = 48000;
const int kPitch = Video::Output::NTSC_WIDTH * 4; // the core's buffer pitch
const int kCropTop = 8, kCropH = 224;             // what a TV showed
const int kUiW = 320, kUiH = 240;
const double kNtscFps = 60.098814, kPalFps = 50.006978;

// ---------------------------------------------------------------------------------------------------------------------
// Small helpers

bool g_profile = false;
bool g_frameskip = true;
bool g_filterLinear = true;
bool g_rewindOn = true;

void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
}

uint64_t now_us() { return SDL_GetPerformanceCounter() * 1000000ULL / SDL_GetPerformanceFrequency(); }

bool file_exists(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0; }
bool is_dir(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }

std::string lower(std::string s) { for (size_t i = 0; i < s.size(); ++i) s[i] = (char)tolower((unsigned char)s[i]); return s; }
std::string ext_of(const std::string &p) { size_t d = p.rfind('.'); return d == std::string::npos ? "" : lower(p.substr(d)); }
std::string base_of(const std::string &p) {
    size_t s = p.rfind('/');
    std::string n = s == std::string::npos ? p : p.substr(s + 1);
    size_t d = n.rfind('.');
    return d == std::string::npos ? n : n.substr(0, d);
}

bool rom_ext(const std::string &e) { return e == ".nes" || e == ".fds" || e == ".unf" || e == ".unif" || e == ".zip"; }

// ---------------------------------------------------------------------------------------------------------------------
// Crash note (playbook 7.5): write(2) only, on an alternate stack.

void wr(const char *s) { if (write(2, s, strlen(s)) < 0) {} }
void wrhex(const char *label, unsigned long v) {
    char b[48]; int n = 0;
    wr(label);
    b[n++] = '0'; b[n++] = 'x';
    for (int sh = 28; sh >= 0; sh -= 4) b[n++] = "0123456789abcdef"[(v >> sh) & 15];
    b[n++] = '\n'; b[n] = 0;
    wr(b);
}
void dumpfile(const char *path) {
    int fd = open(path, 0);
    if (fd < 0) return;
    char buf[1024]; ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) if (write(2, buf, (size_t)n) < 0) break;
    close(fd);
}
void crash_handler(int sig, siginfo_t *si, void *uc) {
    wr("\n=== crash note ===\n");
    wrhex("signal: ", (unsigned long)sig);
    wrhex("fault address: ", (unsigned long)si->si_addr);
#if defined(__arm__) && defined(__linux__)
    ucontext_t *c = (ucontext_t *)uc;
    wrhex("pc: ", c->uc_mcontext.arm_pc);
    wrhex("lr: ", c->uc_mcontext.arm_lr);
    wrhex("sp: ", c->uc_mcontext.arm_sp);
    wrhex("r0: ", c->uc_mcontext.arm_r0);
    wrhex("r1: ", c->uc_mcontext.arm_r1);
#else
    (void)uc;
#endif
    wr("--- /proc/self/status ---\n"); dumpfile("/proc/self/status");
    wr("--- /proc/meminfo ---\n"); dumpfile("/proc/meminfo");
    wr("--- /proc/self/maps ---\n"); dumpfile("/proc/self/maps");
    wr("=== end of crash note ===\n");
    _exit(128 + sig);
}
void install_crash_note() {
    if (getenv("NESTOPIA_NO_CRASH_NOTE")) return;
    static char stack[65536];
    stack_t ss; ss.ss_sp = stack; ss.ss_size = sizeof stack; ss.ss_flags = 0;
    sigaltstack(&ss, NULL); // (this thread; the other threads use their own stacks)
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; ++i) sigaction(sigs[i], &sa, NULL);
}

// ---------------------------------------------------------------------------------------------------------------------
// ROM files: plain files and the first game inside a .zip

uint32_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

bool read_file(const std::string &path, std::vector<uint8_t> &out, size_t limit = 64u << 20) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || (size_t)n > limit) { fclose(f); return false; }
    out.resize((size_t)n);
    size_t got = n ? fread(&out[0], 1, (size_t)n, f) : 0;
    fclose(f);
    return got == (size_t)n;
}

// The first entry of a zip whose extension is a game's. Stored and deflated entries only.
bool zip_first_game(const std::vector<uint8_t> &z, std::vector<uint8_t> &out, std::string &name) {
    if (z.size() < 22) return false;
    size_t e = z.size() - 22;
    size_t lowest = z.size() > 65557 ? z.size() - 65557 : 0;
    while (rd32(&z[e]) != 0x06054b50) { if (e == lowest) return false; --e; }
    uint32_t count = rd16(&z[e + 10]);
    size_t p = rd32(&z[e + 16]);
    for (uint32_t i = 0; i < count; ++i) {
        if (p + 46 > z.size() || rd32(&z[p]) != 0x02014b50) return false;
        uint32_t method = rd16(&z[p + 10]), csize = rd32(&z[p + 20]), usize = rd32(&z[p + 24]);
        uint32_t nlen = rd16(&z[p + 28]), elen = rd16(&z[p + 30]), clen = rd16(&z[p + 32]), lho = rd32(&z[p + 42]);
        if (p + 46 + nlen > z.size()) return false;
        std::string n((const char *)&z[p + 46], nlen);
        p += 46 + nlen + elen + clen;
        std::string x = ext_of(n);
        if (x != ".nes" && x != ".fds" && x != ".unf" && x != ".unif") continue;
        if (usize > (32u << 20) || (size_t)lho + 30 > z.size() || rd32(&z[lho]) != 0x04034b50) return false;
        size_t data = (size_t)lho + 30 + rd16(&z[lho + 26]) + rd16(&z[lho + 28]);
        if (data + csize > z.size()) return false;
        out.assign(usize, 0);
        if (method == 0) {
            if (csize != usize) return false;
            if (usize) memcpy(&out[0], &z[data], usize);
        } else if (method == 8) {
            z_stream s; memset(&s, 0, sizeof s);
            if (inflateInit2(&s, -MAX_WBITS) != Z_OK) return false;
            s.next_in = (Bytef *)&z[data]; s.avail_in = csize;
            s.next_out = usize ? &out[0] : NULL; s.avail_out = usize;
            int r = inflate(&s, Z_FINISH);
            inflateEnd(&s);
            if (r != Z_STREAM_END) return false;
        } else {
            return false;
        }
        name = n;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Shared state

enum Cmd { CMD_NONE = 0, CMD_SAVE, CMD_LOAD, CMD_RESET };

struct Shared {
    // paths
    std::string gameDir, cardDir, romDir, saveDir;
    // pictures: triple buffer (indices), guarded by frameMutex
    uint32_t *buf[3];
    int back, ready, front;
    bool fresh;
    SDL_mutex *frameMutex;
    SDL_cond *frameCond;
    // audio ring
    int16_t *ring;
    std::atomic<uint32_t> rpos, wpos;
    // input (set by the main thread, read by the emulator thread)
    std::atomic<uint32_t> raw[2];   // bit masks, see below
    std::atomic<int> cancelStart;   // bit 0/1: drop that player's pending Start
    // control
    std::atomic<int> quit, wantPause, isPaused, cmd, slot, speedSlow, running;
    std::atomic<int> ff, rw, audioOk;
    // profile
    std::atomic<uint32_t> upUs, presUs, presCount;
    // OSD message from the emulator thread
    SDL_mutex *osdMutex;
    char osd[64];
    uint32_t osdSeq;
    // game
    std::string romPath, saveName;
    bool pal;
    unsigned spf;
};
Shared S;

const uint32_t kRingSize = 16384; // samples, power of two

enum RawBit {
    RB_UP = 1, RB_DOWN = 2, RB_LEFT = 4, RB_RIGHT = 8, RB_A = 16, RB_B = 32, RB_TA = 64, RB_TB = 128,
    RB_SELECT = 256, RB_START = 512
};

void osd(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void osd(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    SDL_LockMutex(S.osdMutex);
    vsnprintf(S.osd, sizeof S.osd, fmt, ap);
    ++S.osdSeq;
    SDL_UnlockMutex(S.osdMutex);
    va_end(ap);
}

// ---------------------------------------------------------------------------------------------------------------------
// The core: callbacks

Emulator g_emu;
Video::Output g_video;
Sound::Output g_sound;
Input::Controllers g_input;
int16_t g_audBuf[1024];
void rewind_clear();
std::atomic<uint32_t> g_padBits[2];

bool NST_CALLBACK cb_videolock(void *, Video::Output &v) {
    v.pixels = S.buf[S.back];
    v.pitch = kPitch;
    return true;
}
void NST_CALLBACK cb_videounlock(void *, Video::Output &) {}

uint32_t ring_fill() { return S.wpos.load() - S.rpos.load(); }

bool g_pushAudio = true; // emulator thread only

bool NST_CALLBACK cb_soundlock(void *, Sound::Output &) {
    if (!g_pushAudio) return true;
    uint32_t w = S.wpos.load();
    if (kRingSize - (w - S.rpos.load()) < S.spf) return true; // never overrun the reader
    for (unsigned i = 0; i < S.spf; ++i) S.ring[(w + i) & (kRingSize - 1)] = g_audBuf[i];
    S.wpos.store(w + S.spf);
    return true;
}
void NST_CALLBACK cb_soundunlock(void *, Sound::Output &) {}

void NST_CALLBACK cb_event(void *, User::Event ev, const void *data) {
    switch (ev) {
    case User::EVENT_CPU_JAM: osd("CPU jammed"); break;
    case User::EVENT_DISPLAY_TIMER: if (data) osd("%s", (const char *)data); break;
    default: break;
    }
}
void NST_CALLBACK cb_log(void *, const char *s, unsigned long) { if (getenv("NESTOPIA_CORE_LOG")) logf("core: %s", s); }

std::string save_path(const char *ext) { return S.saveDir + "/" + S.saveName + ext; }

void NST_CALLBACK cb_file(void *, User::File &file) {
    switch (file.GetAction()) {
    case User::File::LOAD_ROM: { // an XML romset's other files, next to the game
        std::wstring w(file.GetName());
        std::string n(w.begin(), w.end());
        std::string dir = S.romPath.substr(0, S.romPath.rfind('/'));
        std::ifstream f((dir + "/" + n).c_str(), std::ios::in | std::ios::binary);
        if (f.is_open()) file.SetContent(f);
        break;
    }
    case User::File::LOAD_BATTERY: case User::File::LOAD_EEPROM: case User::File::LOAD_TAPE:
    case User::File::LOAD_TURBOFILE: {
        std::ifstream f(save_path(".sav").c_str(), std::ios::in | std::ios::binary);
        if (f.is_open()) file.SetContent(f);
        break;
    }
    case User::File::SAVE_BATTERY: case User::File::SAVE_EEPROM: case User::File::SAVE_TAPE:
    case User::File::SAVE_TURBOFILE: {
        std::ofstream f(save_path(".sav").c_str(), std::ios::out | std::ios::binary);
        const void *data; unsigned long size;
        file.GetContent(data, size);
        if (f.is_open()) f.write((const char *)data, (std::streamsize)size);
        break;
    }
    case User::File::LOAD_FDS: {
        std::ifstream f(save_path(".ups").c_str(), std::ios::in | std::ios::binary);
        if (f.is_open()) file.SetPatchContent(f);
        break;
    }
    case User::File::SAVE_FDS: {
        std::ofstream f(save_path(".ups").c_str(), std::ios::out | std::ios::binary);
        if (f.is_open()) file.GetPatchContent(User::File::PATCH_UPS, f);
        break;
    }
    default: break; // samples of a few Famicom games: not supported
    }
}

bool NST_CALLBACK cb_pad(Input::UserData, Input::Controllers::Pad &pad, unsigned port) {
    pad.buttons = port < 2 ? g_padBits[port].load() : 0;
    return true;
}

bool load_database() {
    Cartridge::Database db(g_emu);
    std::string p = S.gameDir + "/NstDatabase.xml";
    std::ifstream f(p.c_str(), std::ios::in | std::ios::binary);
    if (!f.is_open()) { logf("database: %s not found\n", p.c_str()); return false; }
    uint64_t t0 = now_us();
    db.Load(f);
    db.Enable(true);
    logf("database: loaded in %.0f ms\n", (now_us() - t0) / 1000.0);
    return true;
}

void setup_video() {
    Video video(g_emu);
    Video::RenderState rs;
    rs.bits.mask.r = 0x00ff0000;
    rs.bits.mask.g = 0x0000ff00;
    rs.bits.mask.b = 0x000000ff;
    rs.bits.count = 32;
    rs.filter = Video::RenderState::FILTER_NONE; // the NTSC filter is the costliest thing the core can do: off
    rs.width = Video::Output::WIDTH;
    rs.height = Video::Output::HEIGHT;
    video.GetPalette().SetMode(Video::Palette::MODE_YUV);
    video.SetDecoder(Video::DECODER_CONSUMER);
    if (NES_FAILED(video.SetRenderState(rs))) logf("core rejected the render state\n");
}

void setup_sound() {
    g_sound.samples[0] = g_audBuf;
    g_sound.length[0] = S.spf;
    g_sound.samples[1] = NULL;
    g_sound.length[1] = 0;
    Sound sound(g_emu);
    sound.Mute(false);
    sound.SetSampleRate(kRate);
    sound.SetSpeed(Sound::DEFAULT_SPEED);
    sound.SetVolume(Sound::ALL_CHANNELS, 100);
}

// Called with the emulator thread paused (or not yet running).
bool game_load(const std::string &path) {
    std::vector<uint8_t> data, inner;
    if (!read_file(path, data)) { logf("rom: cannot read %s\n", path.c_str()); return false; }
    if (ext_of(path) == ".zip") {
        std::string n;
        if (!zip_first_game(data, inner, n)) { logf("rom: no game in %s\n", path.c_str()); return false; }
        logf("rom: %s (from the zip)\n", n.c_str());
        data.swap(inner);
    }
    S.romPath = path;
    S.saveName = base_of(path);
    std::string buf((const char *)&data[0], data.size());
    std::istringstream is(buf);

    Machine m(g_emu);
    if (data.size() > 4 && memcmp(&data[0], "FDS\x1a", 4) == 0) {
        Fds fds(g_emu);
        std::ifstream bios((S.gameDir + "/bios/disksys.rom").c_str(), std::ios::in | std::ios::binary);
        if (bios.is_open()) fds.SetBIOS(&bios);
        else logf("fds: bios/disksys.rom is missing\n");
    }
    Nes::Result r = m.Load(is, Machine::FAVORED_NES_NTSC);
    if (NES_FAILED(r)) { logf("rom: the core refused %s (result %d)\n", path.c_str(), (int)r); return false; }
    m.SetMode(m.GetDesiredMode());
    S.pal = m.GetMode() == Machine::PAL;
    S.spf = S.pal ? kRate / 50 : kRate / 60; // 960 or 800: the audio clock then sets 50.0 / 60.0 frames a second
    setup_video();
    setup_sound();

    Input in(g_emu);
    in.AutoSelectAdapter();
    for (int i = 0; i < 4; ++i) in.AutoSelectController(i);
    in.AutoSelectController(4);
    Input::Controllers::Pad::callback.Set(cb_pad, 0);

    if (m.Is(Machine::DISK)) Fds(g_emu).InsertDisk(0, 0);

    rewind_clear();

    m.Power(true);
    logf("rom: running %s, %s, %u audio samples a frame\n", path.c_str(), S.pal ? "PAL" : "NTSC", S.spf);
    return true;
}

void game_unload() {
    Machine m(g_emu);
    rewind_clear();
    if (m.Is(Machine::GAME)) { m.Power(false); m.Unload(); } // writes the battery save through cb_file
}

// ---------------------------------------------------------------------------------------------------------------------
// Rewind. Release 2.0.0 of the core no longer has the old rewinder, so this keeps its own: a save state of the machine
// every second frame, in memory. Rewinding loads the newest one and runs that frame again, one step a frame, so it goes
// backwards at twice the speed of the game. About 20 seconds, within a memory budget (the device has little).

std::deque<std::string> g_snaps;
size_t g_snapBytes = 0;
const size_t kSnapBudget = 20u << 20, kSnapMax = 600;

void rewind_clear() { g_snaps.clear(); g_snapBytes = 0; }
void rewind_capture() {
    std::ostringstream o(std::ios::out | std::ios::binary);
    if (NES_FAILED(Machine(g_emu).SaveState(o))) return;
    g_snaps.push_back(o.str());
    g_snapBytes += g_snaps.back().size();
    while (g_snaps.size() > kSnapMax || g_snapBytes > kSnapBudget) { g_snapBytes -= g_snaps.front().size(); g_snaps.pop_front(); }
}
bool rewind_step() { // false: nothing older is kept
    while (!g_snaps.empty()) {
        std::string s; s.swap(g_snaps.back());
        g_snaps.pop_back();
        g_snapBytes -= s.size();
        std::istringstream is(s, std::ios::in | std::ios::binary);
        if (!NES_FAILED(Machine(g_emu).LoadState(is))) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Save states (on the emulator thread, between frames)

std::string state_path(int slot) {
    char s[16]; snprintf(s, sizeof s, ".s%d", slot + 1);
    return save_path(s);
}
void do_save() {
    int slot = S.slot.load();
    std::string p = state_path(slot), tmp = p + ".tmp";
    {
        std::ofstream f(tmp.c_str(), std::ios::out | std::ios::binary);
        if (!f.is_open() || NES_FAILED(Machine(g_emu).SaveState(f))) { osd("Save failed"); return; }
    }
    if (rename(tmp.c_str(), p.c_str()) != 0) { osd("Save failed"); return; }
    osd("State %d saved", slot + 1);
}
void do_load() {
    int slot = S.slot.load();
    std::ifstream f(state_path(slot).c_str(), std::ios::in | std::ios::binary);
    if (!f.is_open()) { osd("State %d is empty", slot + 1); return; }
    if (NES_FAILED(Machine(g_emu).LoadState(f))) { osd("Load failed"); return; }
    rewind_clear();
    osd("State %d loaded", slot + 1);
}

// ---------------------------------------------------------------------------------------------------------------------
// Emulator thread

uint32_t pad_from_raw(uint32_t r, bool startDown, unsigned turboPhase) {
    using P = Input::Controllers::Pad;
    uint32_t b = 0;
    if (r & RB_UP) b |= P::UP;
    if (r & RB_DOWN) b |= P::DOWN;
    if (r & RB_LEFT) b |= P::LEFT;
    if (r & RB_RIGHT) b |= P::RIGHT;
    if (r & RB_A) b |= P::A;
    if (r & RB_B) b |= P::B;
    if ((r & RB_TA) && (turboPhase & 2)) b |= P::A; // 15 presses a second
    if ((r & RB_TB) && (turboPhase & 2)) b |= P::B;
    if (r & RB_SELECT) b |= P::SELECT;
    if (startDown) b |= P::START;
    return b;
}

int emu_thread(void *) {
    pandory::StartHold hold[2];
    uint64_t deadline = now_us();
    unsigned frame = 0, ffCount = 0;
    int lastSkipped = 0;
    // profile window
    uint64_t winStart = now_us(), execUs = 0;
    unsigned winFrames = 0, winSkipped = 0, uppedAtStart = 0;
    uint64_t waitUs = 0, capUs = 0;
    (void)uppedAtStart;

    while (!S.quit.load()) {
        if (S.wantPause.load() || !S.running.load()) {
            S.isPaused.store(1);
            while ((S.wantPause.load() || !S.running.load()) && !S.quit.load()) SDL_Delay(5);
            S.isPaused.store(0);
            deadline = now_us();
            winStart = now_us(); winFrames = winSkipped = 0; execUs = waitUs = capUs = 0;
            for (int p = 0; p < 2; ++p) hold[p].Cancel();
            continue;
        }

        // Commands (save states, reset)
        int cmd = S.cmd.exchange(CMD_NONE);
        if (cmd == CMD_SAVE) do_save();
        else if (cmd == CMD_LOAD) do_load();
        else if (cmd == CMD_RESET) { Machine(g_emu).Reset(false); rewind_clear(); osd("Reset"); }

        const bool ff = S.ff.load() != 0, rw = S.rw.load() != 0, slow = S.speedSlow.load() != 0;
        const bool special = ff || rw || slow || !S.audioOk.load(); // no sound device: pace by the clock
        const double fps = S.pal ? kPalFps : kNtscFps;

        // Pacing
        uint64_t w0 = now_us();
        if (!special) {
            // The audio clock: wait until the ring holds less than two frames of sound.
            while (!S.quit.load() && !S.wantPause.load() && ring_fill() > 2 * S.spf) SDL_Delay(1);
            deadline = now_us();
        } else {
            double factor = ff ? 3.0 : (slow && !rw ? 0.5 : 1.0);
            deadline += (uint64_t)(1000000.0 / (fps * factor));
            uint64_t n = now_us();
            if (deadline > n) { if (deadline - n > 1500) SDL_Delay((uint32_t)((deadline - n - 500) / 1000)); while (now_us() < deadline) {} }
            else if (n - deadline > 100000) deadline = n; // far behind: do not try to catch up
        }
        waitUs += now_us() - w0;
        g_pushAudio = !special;
        if (special) S.rpos.store(S.wpos.load()); // silence while the speed is not normal

        // Input for this frame
        int cancel = S.cancelStart.exchange(0);
        for (int p = 0; p < 2; ++p) {
            if (cancel & (1 << p)) hold[p].Cancel();
            uint32_t r = S.raw[p].load();
            bool st = hold[p].Step((r & RB_START) != 0);
            g_padBits[p].store(pad_from_raw(r, st, frame >> 1));
        }

        // Drawing this frame? (skip rule: playbook 9.2; fast forward draws every third frame)
        bool draw = true;
        if (ff && (++ffCount % 3) != 0) draw = false;
        if (!special && g_frameskip && !lastSkipped && ring_fill() < S.spf) draw = false; // the last frame ended late
        lastSkipped = draw ? 0 : 1;

        bool run = true;
        if (rw) {
            if (!rewind_step()) { run = false; osd("Nothing older to rewind to"); }
            else draw = true;
        } else if (g_rewindOn && (frame & 1) == 0) {
            uint64_t c0 = now_us();
            rewind_capture();
            capUs += now_us() - c0;
        }
        uint64_t t0 = now_us();
        if (run) g_emu.Execute(draw ? &g_video : NULL, &g_sound, &g_input);
        execUs += now_us() - t0;
        ++frame; ++winFrames;
        if (!draw) ++winSkipped;

        if (draw && run) {
            SDL_LockMutex(S.frameMutex);
            std::swap(S.back, S.ready);
            S.fresh = true;
            SDL_CondSignal(S.frameCond);
            SDL_UnlockMutex(S.frameMutex);
        }

        if (winFrames >= 120) {
            uint64_t t = now_us();
            if (g_profile && !special) {
                uint32_t pc = S.presCount.exchange(0), pu = S.presUs.exchange(0), up = S.upUs.exchange(0);
                logf("profile: %.1f fps | emu %.1f ms (execute) | picture %.1f (upload %.1f present %.1f) | wait %.1f ms a frame "
                     "| rewind snapshots %.2f ms a frame | %u of %u pictures skipped | audio %u\n",
                     winFrames * 1e6 / (double)(t - winStart), execUs / 1000.0 / winFrames,
                     pc ? (up + pu) / 1000.0 / pc : 0.0, pc ? up / 1000.0 / pc : 0.0, pc ? pu / 1000.0 / pc : 0.0,
                     waitUs / 1000.0 / winFrames, capUs / 1000.0 / winFrames, winSkipped, winFrames, ring_fill());
            }
            winStart = t; winFrames = winSkipped = 0; execUs = waitUs = capUs = 0;
        }
    }
    S.isPaused.store(1);
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Audio callback

int g_channels = 1;

void SDLCALL audio_cb(void *, Uint8 *stream, int len) {
    int16_t *out = (int16_t *)stream;
    int n = len / 2;
    uint32_t r = S.rpos.load(), avail = S.wpos.load() - r;
    const int ch = g_channels; // the ring is mono; the device may have taken more channels
    int frames = n / ch;
    for (int i = 0; i < frames; ++i) {
        int16_t v = 0;
        if ((uint32_t)i < avail) v = S.ring[(r + i) & (kRingSize - 1)];
        for (int c = 0; c < ch; ++c) out[i * ch + c] = v;
    }
    S.rpos.store(r + std::min<uint32_t>(avail, (uint32_t)frames));
}

// ---------------------------------------------------------------------------------------------------------------------
// Text and menus (drawn by the main thread into one 320x240 overlay texture)

uint32_t g_ui[kUiW * kUiH];

void ui_clear(uint32_t argb) { for (int i = 0; i < kUiW * kUiH; ++i) g_ui[i] = argb; }
void ui_text(int x, int y, const char *s, uint32_t color) {
    for (; *s; ++s, x += 8) {
        if (x + 8 > kUiW) break;
        const uint8_t *bm = &nesfont[((unsigned char)*s & 0x7f) << 3];
        for (int yy = 0; yy < 8; ++yy)
            for (int xx = 0; xx < 8; ++xx)
                if ((bm[yy] >> xx) & 1) {
                    int px = x + xx, py = y + yy;
                    if (py < kUiH) g_ui[py * kUiW + px] = color;
                }
    }
}
const uint32_t kWhite = 0xffffffff, kOrange = 0xffff9020, kGrey = 0xffa0a0a0, kDim = 0xd0000000, kSolid = 0xff101018;

enum Screen { SCR_BROWSER, SCR_PLAY, SCR_MENU };

struct Entry { std::string name; bool dir; };
std::vector<Entry> g_entries;
std::string g_dir;
int g_sel = 0, g_top = 0;

void browser_scan() {
    g_entries.clear();
    Entry q; q.name = "[ Quit ]"; q.dir = false; g_entries.push_back(q);
    if (g_dir != S.romDir && g_dir.size() > 1) { Entry u; u.name = ".."; u.dir = true; g_entries.push_back(u); }
    std::vector<Entry> dirs, files;
    DIR *d = opendir(g_dir.c_str());
    if (d) {
        while (struct dirent *e = readdir(d)) {
            std::string n = e->d_name;
            if (n == "." || n == ".." || n[0] == '.') continue;
            std::string full = g_dir + "/" + n;
            Entry en; en.name = n; en.dir = is_dir(full);
            if (en.dir) dirs.push_back(en);
            else if (rom_ext(ext_of(n))) files.push_back(en);
        }
        closedir(d);
    }
    struct Cmp { bool operator()(const Entry &a, const Entry &b) const { return lower(a.name) < lower(b.name); } };
    std::sort(dirs.begin(), dirs.end(), Cmp());
    std::sort(files.begin(), files.end(), Cmp());
    g_entries.insert(g_entries.end(), dirs.begin(), dirs.end());
    g_entries.insert(g_entries.end(), files.begin(), files.end());
    g_sel = g_entries.size() > 1 ? 1 : 0;
    if (g_entries.size() > 1 && g_entries[1].name == ".." && g_entries.size() > 2) g_sel = 2;
    g_top = 0;
}

void browser_draw(const char *message) {
    ui_clear(kSolid);
    ui_text(8, 8, "NESTOPIA  -  Pandory DX", kOrange);
    std::string path = g_dir;
    if (path.size() > 38) path = "..." + path.substr(path.size() - 35);
    ui_text(8, 20, path.c_str(), kGrey);
    const int rows = 24;
    if (g_sel < g_top) g_top = g_sel;
    if (g_sel >= g_top + rows) g_top = g_sel - rows + 1;
    for (int i = 0; i < rows && g_top + i < (int)g_entries.size(); ++i) {
        const Entry &e = g_entries[g_top + i];
        std::string n = e.dir && e.name != ".." ? "[" + e.name + "]" : e.name;
        if (n.size() > 36) n = n.substr(0, 36);
        bool sel = g_top + i == g_sel;
        if (sel) ui_text(8, 36 + i * 8, ">", kOrange);
        ui_text(24, 36 + i * 8, n.c_str(), sel ? kWhite : kGrey);
    }
    if (g_entries.size() <= 1) ui_text(24, 44, "No games found in this folder.", kWhite);
    ui_text(8, 232, message && *message ? message : "Up/Down: move   A: open   B: back", kGrey);
}

int g_menuSel = 0;
const char *kMenuItems[] = { "Resume", "Reset", "Save state", "Load state", "State slot", "Slow motion", "Picture", "Choose another game", "Quit" };
const int kMenuCount = 9;
int g_aspect = 0; // 0: pixel-correct 8:7, 1: 4:3 full screen
// g_integer: whole-number factor with nearest filtering (chosen at start from the output size; NESTOPIA_SCALE=integer|fit|stretch).
bool g_integer = false;
int g_outW = 640, g_outH = 480;
int integer_factor(int ow, int oh) { return std::min(ow / 256, oh / kCropH); }

void menu_draw() {
    ui_clear(kDim);
    ui_text(8, 8, "NESTOPIA", kOrange);
    for (int i = 0; i < kMenuCount; ++i) {
        char line[48];
        if (i == 4) snprintf(line, sizeof line, "State slot: %d of 4", S.slot.load() + 1);
        else if (i == 5) snprintf(line, sizeof line, "Slow motion: %s", S.speedSlow.load() ? "on (half speed)" : "off");
        else if (i == 6) snprintf(line, sizeof line, "Picture: %s", g_aspect ? "4:3 full screen" : g_integer ? "whole-number scale" : "pixel correct 8:7");
        else snprintf(line, sizeof line, "%s", kMenuItems[i]);
        bool sel = i == g_menuSel;
        if (sel) ui_text(16, 32 + i * 12, ">", kOrange);
        ui_text(32, 32 + i * 12, line, sel ? kWhite : kGrey);
    }
    ui_text(8, 156, "Keys in the game:", kOrange);
    ui_text(8, 168, "E held: rewind    F held: fast forward", kGrey);
    ui_text(8, 180, "Select+F: save state   Select+E: load", kGrey);
    ui_text(8, 192, "Select+D: slow motion on/off", kGrey);
    ui_text(8, 204, "1+2 together: this menu", kGrey);
    ui_text(8, 232, "Up/Down: move   A: choose   B: resume", kGrey);
}

// ---------------------------------------------------------------------------------------------------------------------
// Main thread

SDL_Window *g_win = NULL;
SDL_Renderer *g_ren = NULL;
SDL_Texture *g_gameTex = NULL, *g_uiTex = NULL;
bool g_haveFrame = false;
// The keys held now, kept from the key-down / key-up events (SDL_GetKeyboardState does not follow events that are pushed,
// which the host button test does: the test then goes through the same path as the cabinet's keys).
Uint8 g_keys[SDL_NUM_SCANCODES];
// Picture size: 0 = the default of the mode (pixel-correct 8:7 fit, or the integer factor), 1 = 4:3 full screen.

void game_pause(bool on) {
    if (on) {
        S.wantPause.store(1);
        for (int i = 0; i < 2000 && !S.isPaused.load(); ++i) SDL_Delay(1);
    } else {
        S.wantPause.store(0);
    }
}

void draw_game(bool osdOn, const char *osdText) {
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
    if (g_haveFrame) {
        int ow, oh;
        SDL_GetRendererOutputSize(g_ren, &ow, &oh);
        SDL_Rect dst;
        if (g_aspect == 1) { dst.x = 0; dst.y = 0; dst.w = ow; dst.h = oh; }
        else if (g_integer && integer_factor(ow, oh) >= 1) {
            int n = integer_factor(ow, oh);
            dst.w = 256 * n; dst.h = kCropH * n; dst.x = (ow - dst.w) / 2; dst.y = (oh - dst.h) / 2;
        } else {
            double aw = 256.0 * 8.0 / 7.0, ah = kCropH;
            double sc = std::min(ow / aw, oh / ah);
            dst.w = (int)(aw * sc); dst.h = (int)(ah * sc);
            dst.x = (ow - dst.w) / 2; dst.y = (oh - dst.h) / 2;
        }
        SDL_Rect src = { 0, kCropTop, 256, kCropH };
        SDL_RenderCopy(g_ren, g_gameTex, &src, &dst);
    }
    if (osdOn) {
        ui_clear(0);
        ui_text(6, 6, osdText, kWhite);
        // a dark strip behind the text
        int len = (int)strlen(osdText) * 8 + 4;
        for (int y = 3; y < 17; ++y) for (int x = 3; x < 3 + len && x < kUiW; ++x)
            if (g_ui[y * kUiW + x] == 0) g_ui[y * kUiW + x] = 0xa0000000;
        SDL_UpdateTexture(g_uiTex, NULL, g_ui, kUiW * 4);
        SDL_RenderCopy(g_ren, g_uiTex, NULL, NULL);
    }
}

} // namespace

int main(int argc, char **argv) {
    install_crash_note();

    // Paths: <card>/pandory/nestopia/<exe>; the game folder is the executable's folder.
    char exe[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) { exe[n] = 0; S.gameDir = exe; S.gameDir = S.gameDir.substr(0, S.gameDir.rfind('/')); }
    else S.gameDir = ".";
    size_t pp = S.gameDir.find("/pandory/");
    S.cardDir = pp == std::string::npos ? S.gameDir : S.gameDir.substr(0, pp);
    S.romDir = S.cardDir + "/roms_fc"; // the default ROM folder
    if (getenv("NESTOPIA_ROMDIR")) S.romDir = getenv("NESTOPIA_ROMDIR");
    S.saveDir = S.gameDir + "/saves";
    mkdir(S.saveDir.c_str(), 0755);

    g_profile = getenv("NESTOPIA_PROFILE") && atoi(getenv("NESTOPIA_PROFILE"));
    g_frameskip = !(getenv("NESTOPIA_FRAMESKIP") && atoi(getenv("NESTOPIA_FRAMESKIP")) == 0);
    g_rewindOn = !(getenv("NESTOPIA_REWIND") && atoi(getenv("NESTOPIA_REWIND")) == 0);
    g_filterLinear = !(getenv("NESTOPIA_FILTER") && atoi(getenv("NESTOPIA_FILTER")) == 0);
    logf("frame skip: %s\nrewind: %s\nprofile: %s\nrom folder: %s\n", g_frameskip ? "on (1 in a row at most)" : "off",
         g_rewindOn ? "on (a snapshot every second frame)" : "off", g_profile ? "on" : "off (set NESTOPIA_PROFILE=1 in the launcher)", S.romDir.c_str());

    // Self test: run frames headless (no window) and print what came out. Used under qemu.
    const char *selftest = getenv("NESTOPIA_SELFTEST");
    std::string startRom;
    for (int i = 1; i < argc; ++i) if (argv[i][0] != '-') startRom = argv[i];

    S.frameMutex = SDL_CreateMutex(); S.frameCond = SDL_CreateCond(); S.osdMutex = SDL_CreateMutex();
    S.osd[0] = 0; S.osdSeq = 0;
    for (int i = 0; i < 3; ++i) { S.buf[i] = (uint32_t *)calloc((size_t)kPitch / 4 * Video::Output::HEIGHT, 4); }
    S.back = 0; S.ready = 1; S.front = 2; S.fresh = false;
    S.ring = (int16_t *)calloc(kRingSize, 2);
    S.rpos = 0; S.wpos = 0;
    S.raw[0] = S.raw[1] = 0; S.cancelStart = 0;
    S.quit = 0; S.wantPause = 0; S.isPaused = 0; S.cmd = 0; S.slot = 0; S.speedSlow = 0; S.running = 0; S.ff = 0; S.rw = 0; S.audioOk = 0;
    S.upUs = S.presUs = S.presCount = 0;
    S.pal = false; S.spf = kRate / 60;
    g_padBits[0] = g_padBits[1] = 0;

    Uint32 flags = SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS;
    if (SDL_Init(flags) != 0) { logf("SDL_Init: %s\n", SDL_GetError()); return 1; }

    Video::Output::lockCallback.Set(cb_videolock, 0);
    Video::Output::unlockCallback.Set(cb_videounlock, 0);
    Sound::Output::lockCallback.Set(cb_soundlock, 0);
    Sound::Output::unlockCallback.Set(cb_soundunlock, 0);
    User::eventCallback.Set(cb_event, 0);
    User::fileIoCallback.Set(cb_file, 0);
    User::logCallback.Set(cb_log, 0);
    if (!load_database()) logf("warning: games will load without the database (some mappers may need it)\n");

    // ----- headless self test
    if (selftest) {
        if (startRom.empty() || !game_load(startRom)) return 2;
        int frames = atoi(selftest) > 0 ? atoi(selftest) : 120;
        S.back = 0;
        std::vector<uint32_t> seen;
        for (int i = 0; i < frames; ++i) {
            g_padBits[0].store(i > 10 && i < 20 ? Input::Controllers::Pad::START : 0);
            g_pushAudio = false;
            if (i >= 60) rewind_capture(); // one snapshot before each of the last frames, as the emulator thread does
            g_emu.Execute(&g_video, &g_sound, &g_input);
            if (i >= 60) seen.push_back(S.buf[0][(kCropTop + 10) * (kPitch / 4) + 10]);
        }
        {   // rewind: the k-th step back must show the picture of frame (frames - k)
            int bad = 0, steps = std::min<int>(40, (int)seen.size() - 1);
            for (int k = 1; k <= steps; ++k) {
                if (!rewind_step()) { ++bad; break; }
                g_emu.Execute(&g_video, &g_sound, &g_input);
                if (S.buf[0][(kCropTop + 10) * (kPitch / 4) + 10] != seen[seen.size() - k]) ++bad;
            }
            logf("selftest: rewind %d steps, %d wrong (%zu snapshots kept, %zu bytes)\n", steps, bad, g_snaps.size(), g_snapBytes);
        }
        uint32_t px = S.buf[0][(kCropTop + 10) * (kPitch / 4) + 10];
        uint64_t sum = 0; int16_t peak = 0;
        for (int y = 0; y < 240; ++y) for (int x = 0; x < 256; ++x) sum += S.buf[0][y * (kPitch / 4) + x];
        for (unsigned i = 0; i < S.spf; ++i) peak = std::max<int16_t>(peak, (int16_t)abs(g_audBuf[i]));
        logf("selftest: %d frames, pixel(10,18)=%08x, picture sum=%llu, last frame's loudest sample=%d\n", frames, px,
             (unsigned long long)sum, peak);
        // save state round trip
        S.slot = 0; S.saveName = "selftest";
        do_save();
        do_load();
        { std::ostringstream o; Machine(g_emu).SaveState(o); logf("selftest: state size %lu bytes\n", (unsigned long)o.str().size()); }
        game_unload();
        return 0;
    }

    // ----- window, renderer
    int winW = 640, winH = 480; Uint32 winFlags = SDL_WINDOW_FULLSCREEN_DESKTOP;
#ifdef NESTOPIA_PANDORY_TEST // host builds only: a window of an exact size (NESTOPIA_TEST_WINDOW=1280x720)
    if (getenv("NESTOPIA_TEST_WINDOW") && sscanf(getenv("NESTOPIA_TEST_WINDOW"), "%dx%d", &winW, &winH) == 2) winFlags = 0;
#endif
    g_win = SDL_CreateWindow("Nestopia", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, winW, winH, winFlags);
    if (!g_win) { logf("SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED);
    if (!g_ren) { logf("accelerated renderer: %s; trying the software renderer\n", SDL_GetError()); g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE); }
    if (!g_ren) { logf("SDL_CreateRenderer: %s\n", SDL_GetError()); return 1; }
    { SDL_RendererInfo ri; SDL_GetRendererInfo(g_ren, &ri); logf("Renderer: %s (%s)\n", ri.name, (ri.flags & SDL_RENDERER_ACCELERATED) ? "accelerated" : "software"); }
    SDL_ShowCursor(SDL_DISABLE);
    {   // Picture size (CLAUDE.md 5): the GPU scales, the CPU does nothing extra. 640x480 keeps the pixel-correct fit;
        // other outputs get a whole-number factor when that leaves a big enough picture.
        SDL_GetRendererOutputSize(g_ren, &g_outW, &g_outH);
        int n = integer_factor(g_outW, g_outH);
        const char *want = getenv("NESTOPIA_SCALE");
        bool bigEnough = n >= 1 && kCropH * n * 10 >= g_outH * 6;
        if (want && !strcmp(want, "integer")) g_integer = n >= 1;
        else if (want && !strcmp(want, "fit")) g_integer = false;
        else if (want && !strcmp(want, "stretch")) { g_integer = false; g_aspect = 1; }
        else g_integer = bigEnough && !(g_outW == 640 && g_outH == 480);
        if (g_aspect == 1) logf("display: %dx%d, game 256x%d, stretched to the whole screen (NESTOPIA_SCALE=stretch)\n", g_outW, g_outH, kCropH);
        else if (g_integer) logf("display: %dx%d, game 256x%d, integer %dx (%dx%d)\n", g_outW, g_outH, kCropH, n, 256 * n, kCropH * n);
        else {
            double aw = 256.0 * 8.0 / 7.0, sc = std::min(g_outW / aw, g_outH / (double)kCropH);
            logf("display: %dx%d, game 256x%d, fit %.2fx 8:7 (%dx%d)\n", g_outW, g_outH, kCropH, sc, (int)(aw * sc), (int)(kCropH * sc));
        }
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, (g_filterLinear && !g_integer) ? "1" : "0"); // 2.0.7: the filter is fixed at creation
    g_gameTex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, 256, Video::Output::HEIGHT);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0"); // the overlay: crisp
    g_uiTex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, kUiW, kUiH);
    if (!g_gameTex || !g_uiTex) { logf("SDL_CreateTexture: %s\n", SDL_GetError()); return 1; }
    SDL_SetTextureBlendMode(g_uiTex, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        char guid[40]; SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i), guid, sizeof guid);
        logf("Joystick %d: %s, %s (not used: the cabinet's buttons are keys)\n", i, SDL_JoystickNameForIndex(i), guid);
    }

    // ----- audio
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = kRate; want.format = AUDIO_S16SYS; want.channels = 1; want.samples = 1024; want.callback = audio_cb;
    // The card can be busy at start ("Device or resource busy" on SDL's default PCM): the launcher sets AUDIODEV=internal;
    // retry a few times, then try the other choice (AUDIODEV unset, never an empty string), and log every failure.
    SDL_AudioDeviceID adev = 0;
    for (int attempt = 0; attempt < 8 && adev == 0; ++attempt) {
        if (attempt == 4 && getenv("AUDIODEV")) { logf("audio: giving up AUDIODEV=%s, trying the default device\n", getenv("AUDIODEV")); unsetenv("AUDIODEV"); }
        if (attempt) SDL_Delay(250);
        adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (adev == 0) logf("audio: open failed (try %d, AUDIODEV=%s): %s\n", attempt + 1, getenv("AUDIODEV") ? getenv("AUDIODEV") : "(unset)", SDL_GetError());
    }
    if (adev == 0) logf("Audio: no sound\n");
    else {
        g_channels = have.channels;
        logf("audio: opened, device %d Hz, %d channels, %d frames a buffer (%s), AUDIODEV=%s\n", have.freq, have.channels, have.samples,
             SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?", getenv("AUDIODEV") ? getenv("AUDIODEV") : "(unset)");
        SDL_PauseAudioDevice(adev, 0);
        S.audioOk.store(1);
    }

    // ----- go
    SDL_Thread *emuThread = SDL_CreateThread(emu_thread, "emulator", NULL);
    if (!emuThread) { logf("cannot start the emulator thread: %s\n", SDL_GetError()); return 1; }

    Screen screen = SCR_BROWSER;
    g_dir = S.romDir;
    if (!is_dir(g_dir)) {
        const char *cands[] = { "/media/usb0/roms_fc", "/media/sdcard/roms_fc", "/mnt/sdcard/roms_fc", "/media/mmcblk1p1/roms_fc" };
        for (size_t i = 0; i < 4; ++i) if (is_dir(cands[i])) { g_dir = S.romDir = cands[i]; break; }
    }
    std::string message;
    bool uiDirty = true;
    int keyLogged = 0;
    bool chordLatched = false;
    uint32_t osdShownSeq = 0, osdUntil = 0;
    char osdText[64] = "";
    const Uint8 *ks = g_keys;

    auto start_game = [&](const std::string &path) -> bool {
        game_pause(true);
        game_unload();
        bool ok = game_load(path);
        S.slot = 0;
        if (ok) { g_haveFrame = false; S.running.store(1); S.cmd.store(CMD_NONE); }
        game_pause(false);
        return ok;
    };
    auto stop_game = [&]() {
        S.running.store(0);
        game_pause(true);
        game_unload();
        game_pause(false);
        g_haveFrame = false;
    };

    if (!startRom.empty()) {
        if (start_game(startRom)) screen = SCR_PLAY;
        else { message = "Could not load that game"; browser_scan(); }
    } else {
        browser_scan();
    }
    if (screen == SCR_BROWSER) browser_draw(message.c_str());

    bool quit = false;
#ifdef NESTOPIA_PANDORY_TEST
    // Host test hooks (never built for the device). NESTOPIA_TEST_KEYS="frame:scancode:d;frame:scancode:u;..." pushes real
    // SDL_KEYDOWN / SDL_KEYUP events with the cabinet's scancodes into the event queue, one main-loop pass per "frame", so the
    // game's own input path handles them. Every change of state is printed as a "T" line. NESTOPIA_TEST_EXIT=<frame> ends the run,
    // NESTOPIA_TEST_SHOT="<frame>:<path>" writes the window and the source picture (PPM) after that frame.
    struct TestKey { int frame, sc; bool down; };
    std::vector<TestKey> tkeys;
    if (const char *tk = getenv("NESTOPIA_TEST_KEYS")) {
        const char *q = tk; int f, sc; char ud;
        while (sscanf(q, "%d:%d:%c", &f, &sc, &ud) == 3) {
            tkeys.push_back({ f, sc, ud == 'd' });
            const char *semi = strchr(q, ';'); if (!semi) break; q = semi + 1;
        }
    }
    int tExit = getenv("NESTOPIA_TEST_EXIT") ? atoi(getenv("NESTOPIA_TEST_EXIT")) : 0;
    int tShotFrame = -1; std::string tShotPath;
    if (const char *sh = getenv("NESTOPIA_TEST_SHOT")) { tShotFrame = atoi(sh); const char *c = strchr(sh, ':'); if (c) tShotPath = c + 1; }
    int tFrame = 0; char tLast[256] = "";
    bool tLimit = false;
#endif
    while (!quit) {
#ifdef NESTOPIA_PANDORY_TEST
        ++tFrame;
        for (size_t i = 0; i < tkeys.size(); ++i) if (tkeys[i].frame == tFrame) {
            SDL_Event te; SDL_zero(te);
            te.type = tkeys[i].down ? SDL_KEYDOWN : SDL_KEYUP; te.key.state = tkeys[i].down ? SDL_PRESSED : SDL_RELEASED;
            te.key.repeat = 0; te.key.keysym.scancode = (SDL_Scancode)tkeys[i].sc;
            SDL_PushEvent(&te);
        }
#endif
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) { quit = true; break; }
            if (ev.type == SDL_KEYUP && ev.key.keysym.scancode < SDL_NUM_SCANCODES) g_keys[ev.key.keysym.scancode] = 0;
            if (ev.type != SDL_KEYDOWN) continue;
            SDL_Scancode sc = ev.key.keysym.scancode;
            if (sc < SDL_NUM_SCANCODES) g_keys[sc] = 1;
            bool rep = ev.key.repeat != 0;
            if (keyLogged < 24 && !rep) { logf("key: scancode %d\n", (int)sc); ++keyLogged; }

            // 1+2: the menu (works with no Select and no F1)
            if (screen != SCR_BROWSER && (sc == SDL_SCANCODE_1 || sc == SDL_SCANCODE_2)) {
                bool other = ks[sc == SDL_SCANCODE_1 ? SDL_SCANCODE_2 : SDL_SCANCODE_1] != 0;
                if (pandory::ChordDown(true, rep, other, chordLatched)) {
                    S.cancelStart.fetch_or(3);
                    if (screen == SCR_PLAY) { screen = SCR_MENU; g_menuSel = 0; game_pause(true); }
                    else { screen = SCR_PLAY; game_pause(false); }
                    uiDirty = true;
                }
                continue;
            }
            if (chordLatched && (sc == SDL_SCANCODE_1 || sc == SDL_SCANCODE_2)) continue;

            bool up = sc == SDL_SCANCODE_UP || sc == SDL_SCANCODE_PAGEUP;
            bool down = sc == SDL_SCANCODE_DOWN || sc == SDL_SCANCODE_PAGEDOWN;
            bool ok = (sc == SDL_SCANCODE_A || sc == SDL_SCANCODE_K) && !rep;
            bool back = (sc == SDL_SCANCODE_B || sc == SDL_SCANCODE_L) && !rep;

            if (screen == SCR_BROWSER) {
                if (up && g_sel > 0) { --g_sel; uiDirty = true; }
                if (down && g_sel + 1 < (int)g_entries.size()) { ++g_sel; uiDirty = true; }
                if (sc == SDL_SCANCODE_HOME) { g_sel = 0; uiDirty = true; }
                if (sc == SDL_SCANCODE_END) { g_sel = (int)g_entries.size() - 1; uiDirty = true; }
                if (back && g_dir != S.romDir) {
                    size_t s = g_dir.rfind('/');
                    if (s != std::string::npos && s > 0) { g_dir = g_dir.substr(0, s); browser_scan(); uiDirty = true; }
                }
                if (ok && g_sel < (int)g_entries.size()) {
                    const Entry &e = g_entries[g_sel];
                    if (e.name == "[ Quit ]" && !e.dir) quit = true;
                    else if (e.dir && e.name == "..") { g_dir = g_dir.substr(0, g_dir.rfind('/')); browser_scan(); uiDirty = true; }
                    else if (e.dir) { g_dir += "/" + e.name; browser_scan(); uiDirty = true; }
                    else {
                        message = "Loading...";
                        browser_draw(message.c_str());
                        SDL_UpdateTexture(g_uiTex, NULL, g_ui, kUiW * 4);
                        SDL_RenderClear(g_ren); SDL_RenderCopy(g_ren, g_uiTex, NULL, NULL); SDL_RenderPresent(g_ren);
                        if (start_game(g_dir + "/" + e.name)) { screen = SCR_PLAY; message.clear(); }
                        else message = "That game could not be loaded";
                        uiDirty = true;
                    }
                }
            } else if (screen == SCR_MENU) {
                if (up && g_menuSel > 0) { --g_menuSel; uiDirty = true; }
                if (down && g_menuSel + 1 < kMenuCount) { ++g_menuSel; uiDirty = true; }
                if (back) { screen = SCR_PLAY; game_pause(false); S.cancelStart.fetch_or(3); uiDirty = true; }
                if (ok) {
                    switch (g_menuSel) {
                    case 0: screen = SCR_PLAY; game_pause(false); break;
                    case 1: S.cmd.store(CMD_RESET); screen = SCR_PLAY; game_pause(false); break;
                    case 2: S.cmd.store(CMD_SAVE); screen = SCR_PLAY; game_pause(false); break;
                    case 3: S.cmd.store(CMD_LOAD); screen = SCR_PLAY; game_pause(false); break;
                    case 4: S.slot.store((S.slot.load() + 1) % 4); break;
                    case 5: S.speedSlow.store(!S.speedSlow.load()); break;
                    case 6: g_aspect = !g_aspect; break;
                    case 7: stop_game(); browser_scan(); screen = SCR_BROWSER; break;
                    case 8: quit = true; break;
                    }
                    S.cancelStart.fetch_or(3);
                    uiDirty = true;
                }
            } else { // playing: the shortcuts (E and F are free buttons on the cabinet)
                bool sel = ks[SDL_SCANCODE_I] != 0;
                if (!rep && sel && sc == SDL_SCANCODE_F) S.cmd.store(CMD_SAVE);
                else if (!rep && sel && sc == SDL_SCANCODE_E) S.cmd.store(CMD_LOAD);
                else if (!rep && sel && sc == SDL_SCANCODE_D) {
                    int v = !S.speedSlow.load(); S.speedSlow.store(v); osd(v ? "Slow motion" : "Normal speed");
                }
            }
        }
        if (quit) break;

        // Held keys -> the emulator's input
        if (screen == SCR_PLAY) {
            uint32_t r0 = 0, r1 = 0;
            if (ks[SDL_SCANCODE_UP]) r0 |= RB_UP;
            if (ks[SDL_SCANCODE_DOWN]) r0 |= RB_DOWN;
            if (ks[SDL_SCANCODE_LEFT]) r0 |= RB_LEFT;
            if (ks[SDL_SCANCODE_RIGHT]) r0 |= RB_RIGHT;
            if (ks[SDL_SCANCODE_A]) r0 |= RB_A;
            if (ks[SDL_SCANCODE_B]) r0 |= RB_B;
            if (ks[SDL_SCANCODE_C]) r0 |= RB_TA;
            if (ks[SDL_SCANCODE_D]) r0 |= RB_TB;
            if (ks[SDL_SCANCODE_I]) r0 |= RB_SELECT;
            if (ks[SDL_SCANCODE_1]) r0 |= RB_START;
            if (ks[SDL_SCANCODE_PAGEUP]) r1 |= RB_UP;
            if (ks[SDL_SCANCODE_PAGEDOWN]) r1 |= RB_DOWN;
            if (ks[SDL_SCANCODE_HOME]) r1 |= RB_LEFT;
            if (ks[SDL_SCANCODE_END]) r1 |= RB_RIGHT;
            if (ks[SDL_SCANCODE_K]) r1 |= RB_A;
            if (ks[SDL_SCANCODE_L]) r1 |= RB_B;
            if (ks[SDL_SCANCODE_M]) r1 |= RB_TA;
            if (ks[SDL_SCANCODE_N]) r1 |= RB_TB;
            if (ks[SDL_SCANCODE_9]) r1 |= RB_SELECT;
            if (ks[SDL_SCANCODE_2]) r1 |= RB_START;
            S.raw[0].store(r0); S.raw[1].store(r1);
            S.rw.store(ks[SDL_SCANCODE_E] && !ks[SDL_SCANCODE_I]);
            S.ff.store(ks[SDL_SCANCODE_F] && !ks[SDL_SCANCODE_I]);
            pandory::ChordRelease(ks[SDL_SCANCODE_1] != 0, ks[SDL_SCANCODE_2] != 0, chordLatched);
        } else {
            S.raw[0].store(0); S.raw[1].store(0); S.rw.store(0); S.ff.store(0);
            pandory::ChordRelease(ks[SDL_SCANCODE_1] != 0, ks[SDL_SCANCODE_2] != 0, chordLatched);
        }

        // OSD message
        SDL_LockMutex(S.osdMutex);
        if (S.osdSeq != osdShownSeq) { osdShownSeq = S.osdSeq; snprintf(osdText, sizeof osdText, "%s", S.osd); osdUntil = SDL_GetTicks() + 1800; }
        SDL_UnlockMutex(S.osdMutex);
        bool osdOn = SDL_GetTicks() < osdUntil;
        if (S.ff.load() || S.rw.load()) { snprintf(osdText, sizeof osdText, "%s", S.rw.load() ? "<< Rewind" : "Fast forward >>"); osdOn = true; osdUntil = 0; }

#ifdef NESTOPIA_PANDORY_TEST
        {
            char now[256];
            snprintf(now, sizeof now, "screen=%s pad0=%x pad1=%x rewind=%d ffwd=%d slow=%d slot=%d menusel=%d sel=%d running=%d",
                     screen == SCR_BROWSER ? "browser" : screen == SCR_MENU ? "menu" : "play", (unsigned)g_padBits[0].load(),
                     (unsigned)g_padBits[1].load(), (int)S.rw.load(), (int)S.ff.load(), (int)S.speedSlow.load(), (int)S.slot.load(),
                     g_menuSel, g_sel, (int)S.running.load());
            if (strcmp(now, tLast)) { fprintf(stderr, "T f=%d %s\n", tFrame, now); strcpy(tLast, now); }
            if (tExit && tFrame >= tExit) { tLimit = true; quit = true; }
        }
#endif

        // Pictures
        bool newFrame = false;
        if (screen == SCR_PLAY || screen == SCR_MENU) {
            SDL_LockMutex(S.frameMutex);
            if (!S.fresh && screen == SCR_PLAY) SDL_CondWaitTimeout(S.frameCond, S.frameMutex, 16);
            if (S.fresh) { std::swap(S.front, S.ready); S.fresh = false; newFrame = true; }
            SDL_UnlockMutex(S.frameMutex);
            if (newFrame) {
                uint64_t t0 = now_us();
                SDL_UpdateTexture(g_gameTex, NULL, S.buf[S.front], kPitch);
                g_haveFrame = true;
                S.upUs.fetch_add((uint32_t)(now_us() - t0));
            }
        }

        if (screen == SCR_BROWSER) {
            if (uiDirty) { browser_draw(message.c_str()); SDL_UpdateTexture(g_uiTex, NULL, g_ui, kUiW * 4); uiDirty = false; }
            SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255); SDL_RenderClear(g_ren);
            SDL_RenderCopy(g_ren, g_uiTex, NULL, NULL);
            SDL_RenderPresent(g_ren);
            SDL_Delay(16);
        } else if (screen == SCR_MENU) {
            if (uiDirty) { menu_draw(); SDL_UpdateTexture(g_uiTex, NULL, g_ui, kUiW * 4); uiDirty = false; }
            draw_game(false, "");
            SDL_RenderCopy(g_ren, g_uiTex, NULL, NULL);
            SDL_RenderPresent(g_ren);
            SDL_Delay(16);
        } else if (newFrame || osdOn || S.ff.load() || S.rw.load()) {
            uint64_t t0 = now_us();
            draw_game(osdOn, osdText);
            SDL_RenderPresent(g_ren);
            S.presUs.fetch_add((uint32_t)(now_us() - t0));
            S.presCount.fetch_add(1);
        } else if (uiDirty) {
            uiDirty = false;
            draw_game(false, "");
            SDL_RenderPresent(g_ren);
        }
        if (screen == SCR_PLAY && !S.running.load()) SDL_Delay(5);
#ifdef NESTOPIA_PANDORY_TEST
        if (tFrame == tShotFrame && !tShotPath.empty()) {
            int w, h; SDL_GetRendererOutputSize(g_ren, &w, &h);
            std::vector<uint32_t> px((size_t)w * h);
            if (SDL_RenderReadPixels(g_ren, NULL, SDL_PIXELFORMAT_ARGB8888, px.data(), w * 4) == 0) {
                FILE *f = fopen(tShotPath.c_str(), "wb"); fprintf(f, "P6\n%d %d\n255\n", w, h);
                for (size_t i = 0; i < px.size(); ++i) { unsigned char c[3] = { (unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i] }; fwrite(c, 1, 3, f); }
                fclose(f);
                f = fopen((tShotPath + ".src").c_str(), "wb"); fprintf(f, "P6\n256 %d\n255\n", kCropH);
                for (int y = 0; y < kCropH; ++y) for (int x = 0; x < 256; ++x) {
                    uint32_t v = S.buf[S.front][(kCropTop + y) * (kPitch / 4) + x];
                    unsigned char c[3] = { (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v }; fwrite(c, 1, 3, f); }
                fclose(f);
                fprintf(stderr, "T shot %dx%d written\n", w, h);
            } else fprintf(stderr, "T shot failed: %s\n", SDL_GetError());
        }
#endif
    }
#ifdef NESTOPIA_PANDORY_TEST
    fprintf(stderr, "T exit: %s\n", tLimit ? "frame limit" : "game quit");
#endif

    S.quit.store(1);
    S.running.store(0);
    SDL_WaitThread(emuThread, NULL);
    game_unload();
    if (adev) SDL_CloseAudioDevice(adev);
    SDL_DestroyTexture(g_gameTex); SDL_DestroyTexture(g_uiTex);
    SDL_DestroyRenderer(g_ren); SDL_DestroyWindow(g_win);
    SDL_Quit();
    return 0;
}
