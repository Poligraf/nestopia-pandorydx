// SPDX-License-Identifier: GPL-2.0-or-later
// Pandory DX port of Nestopia: the cabinet's Start keys (1 and 2), frame by frame.
// Pure: the clock is the number of frames it is stepped with, so it can be unit-tested (tests/startfilter_test.cpp).
//
// The menu opens with 1+2 pressed together (a cabinet may have no Select and no F1). So that the first of the two keys
// does nothing in the game, a Start press is held back for kHoldBack frames; if the chord arrives meanwhile, Cancel()
// drops it. A tap shorter than that still reaches the game: Start is then given for kPulse frames. (An NES is not a coin
// machine: there is no coin step here, unlike the arcade filter in the playbook's Appendix B.)
#pragma once

namespace pandory {

class StartHold {
public:
    static constexpr int kHoldBack = 5; // frames (about 83 ms) before the game sees anything
    static constexpr int kPulse = 4;    // the shortest Start the game gets

    // `down`: the key as it is this frame. Returns whether the game gets Start this frame.
    bool Step(bool down) {
        const bool pressed = down && !m_was;
        m_was = down;
        if (m_blocked) {
            m_blocked = down; // after a chord or the menu: nothing until the key is let go
            return false;
        }
        if (m_age < 0) {
            if (!pressed) {
                return false;
            }
            m_age = 0;
        }
        const int age = m_age++;
        if (age < kHoldBack) {
            return false;
        }
        const bool out = down || age < kHoldBack + kPulse;
        if (!out) {
            m_age = -1; // done: the next press starts again
        }
        return out;
    }

    // The chord came (or the menu is open): what was pressed comes to nothing, and nothing more until let go.
    void Cancel() {
        m_age = -1;
        m_blocked = true;
    }

    bool Busy() const { return m_age >= 0; }

private:
    int m_age = -1;
    bool m_was = false;
    bool m_blocked = false;
};

// Is this key-down the second of a 1+2 chord? (`other`: the other Start key is held now)
inline bool ChordDown(bool isStartKey, bool repeat, bool other, bool &latched) {
    if (!isStartKey || repeat || latched || !other) {
        return false;
    }
    latched = true; // once, until both are let go
    return true;
}
inline void ChordRelease(bool oneHeld, bool twoHeld, bool &latched) {
    if (!oneHeld && !twoHeld) {
        latched = false;
    }
}

} // namespace pandory
