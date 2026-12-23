#pragma once

#include <cstddef>
#include <cstdint>

// ============================================================================
// Boot-loop guard for the EPR startup restore (pure, hardware-free)
// ============================================================================
// Restoring 28/36/48 V can make a charger hard-reset, which cuts the board's own
// supply. Without a trace of the failed attempt the next boot tries again, forever.
//
// The trace is an append-only byte log in its own flash sector: one byte when an
// attempt starts, one once the voltage was really reached, one once the board has survived
// it. Programming a byte needs no erase, so it is quick, causes little wear and cannot
// corrupt the settings when power dies.
// Settings owns the flash access; this header only interprets the bytes.
// ============================================================================

namespace RestoreGuard {

constexpr uint8_t BLANK = 0xFF;
constexpr uint8_t ATTEMPT = 0x5A;
constexpr uint8_t REACHED = 0xC3;
constexpr uint8_t ENDED = 0xA5;

// Power lost before the target was reached is probably the charger refusing it. Lost just
// after, it is probably the user unplugging: that counts less, but still counts, so that a
// charger giving up at that point cannot loop forever either. Three refusals or nine quick
// unplugs in a row block. Power lost after ENDED is not counted at all.
constexpr uint8_t COST_ATTEMPT = 3;
constexpr uint8_t COST_REACHED = 1;
constexpr uint8_t COST_LIMIT = 9;

struct State {
    size_t next;   // Index of the first blank byte (== size when the log is full)
    uint8_t cost;  // Cost of the attempts since the last ENDED byte (saturates)
};

inline State scan(const uint8_t* log, size_t size) {
    State state{0, 0};
    bool in_attempt = false;
    while (state.next < size && log[state.next] != BLANK) {
        const uint8_t entry = log[state.next];
        if (entry == ATTEMPT) {
            if (state.cost <= 255 - COST_ATTEMPT) state.cost += COST_ATTEMPT;
        } else if (entry == REACHED) {
            if (in_attempt) state.cost -= COST_ATTEMPT - COST_REACHED;
        } else {
            state.cost = 0;  // ENDED, or foreign data: never block on garbage
        }
        in_attempt = (entry == ATTEMPT);
        state.next++;
    }
    return state;
}

inline bool isBlocked(const State& state) {
    return state.cost >= COST_LIMIT;
}

// An attempt needs three bytes: ATTEMPT now, REACHED and ENDED later.
inline bool hasRoomForAttempt(const State& state, size_t size) {
    return state.next + 3 <= size;
}

}  // namespace RestoreGuard
