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
// attempt starts, one once the board has survived it. Programming a byte needs no erase,
// so it is quick, causes little wear and cannot corrupt the settings when power dies.
// Settings owns the flash access; this header only interprets the bytes.
// ============================================================================

namespace RestoreGuard {

constexpr uint8_t BLANK = 0xFF;
constexpr uint8_t ATTEMPT = 0x5A;
constexpr uint8_t ENDED = 0xA5;

// Attempts in a row that may die before the restore is skipped. More than one, so that
// unplugging the charger during or just after the climb does not disable it.
constexpr uint8_t MAX_UNFINISHED = 3;

struct State {
    size_t next;         // Index of the first blank byte (== size when the log is full)
    uint8_t unfinished;  // Attempts since the last ENDED byte (saturates at 255)
};

inline State scan(const uint8_t* log, size_t size) {
    State state{0, 0};
    while (state.next < size && log[state.next] != BLANK) {
        if (log[state.next] == ATTEMPT) {
            if (state.unfinished < 255) state.unfinished++;
        } else {
            state.unfinished = 0;  // ENDED, or foreign data: never block on garbage
        }
        state.next++;
    }
    return state;
}

inline bool isBlocked(const State& state) {
    return state.unfinished >= MAX_UNFINISHED;
}

// An attempt needs two bytes: ATTEMPT now, ENDED later.
inline bool hasRoomForAttempt(const State& state, size_t size) {
    return state.next + 2 <= size;
}

}  // namespace RestoreGuard
