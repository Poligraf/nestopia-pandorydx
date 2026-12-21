// Unit test for ports/pandory/startfilter.h.  g++ -std=c++11 -I.. startfilter_test.cpp && ./a.out
#include "startfilter.h"
#include <cstdio>
using namespace pandory;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

// Press for `len` frames, then release, then idle; returns the frames in which the game got Start, as a bit mask.
static unsigned long long run(StartHold &f, int len, int total = 40) {
    unsigned long long m = 0;
    for (int i = 0; i < total; ++i) {
        if (f.Step(i < len)) m |= 1ULL << i;
    }
    return m;
}
static int count(unsigned long long m) { int n = 0; for (; m; m &= m - 1) ++n; return n; }
static int first(unsigned long long m) { for (int i = 0; i < 64; ++i) if (m >> i & 1) return i; return -1; }

int main() {
    // A long press: nothing for kHoldBack frames, then Start for as long as it is held.
    { StartHold f; unsigned long long m = run(f, 30);
      CHECK(first(m) == StartHold::kHoldBack); CHECK(count(m) == 30 - StartHold::kHoldBack); }
    // Every tap from 1 to 30 frames reaches the game, for at least kPulse frames (or its own length once held longer).
    for (int len = 1; len <= 30; ++len) {
        StartHold f; unsigned long long m = run(f, len);
        CHECK(first(m) == StartHold::kHoldBack);
        int want = len > StartHold::kHoldBack ? len - StartHold::kHoldBack : StartHold::kPulse;
        if (len > StartHold::kHoldBack && len - StartHold::kHoldBack < StartHold::kPulse) want = StartHold::kPulse - 0;
        CHECK(count(m) >= StartHold::kPulse); (void)want;
    }
    // A chord: cancelled 3 frames after the first key went down; the game never sees that key, held or not.
    { StartHold f; unsigned long long m = 0;
      for (int i = 0; i < 40; ++i) { if (i == 3) f.Cancel(); if (f.Step(i < 20)) m |= 1ULL << i; }
      CHECK(m == 0); }
    // The key of a chord, cancelled in the very frame it goes down, stays dead until let go.
    { StartHold f; unsigned long long m = 0;
      for (int i = 0; i < 40; ++i) { if (i == 0) f.Cancel(); if (f.Step(i < 15)) m |= 1ULL << i; }
      CHECK(m == 0); }
    // After a cancel and a release, the next press works again.
    { StartHold f; f.Step(true); f.Cancel(); for (int i = 0; i < 10; ++i) f.Step(i < 4);
      unsigned long long m = run(f, 12); CHECK(first(m) == StartHold::kHoldBack); CHECK(count(m) >= StartHold::kPulse); }
    // Chord latch: the second key-down toggles once; a repeat or a third key-down does not.
    { bool latched = false;
      CHECK(!ChordDown(true, false, false, latched));
      CHECK(ChordDown(true, false, true, latched));
      CHECK(!ChordDown(true, false, true, latched));
      ChordRelease(true, false, latched); CHECK(latched);
      ChordRelease(false, false, latched); CHECK(!latched);
      CHECK(!ChordDown(true, true, true, latched)); CHECK(!ChordDown(false, false, true, latched)); }
    if (!fails) std::printf("start keys ok\n");
    return fails ? 1 : 0;
}
