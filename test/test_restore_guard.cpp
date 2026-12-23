// Host unit tests for the EPR restore boot-loop guard (src/logic/restore_guard.h).

#include <snitch/snitch.hpp>

#include <cstring>

#include "logic/restore_guard.h"

using namespace RestoreGuard;

namespace {

struct Log {
    uint8_t bytes[16];
    Log() { memset(bytes, BLANK, sizeof(bytes)); }
    void append(uint8_t value) { bytes[scan(bytes, sizeof(bytes)).next] = value; }
    State state() const { return scan(bytes, sizeof(bytes)); }
};

}  // namespace

TEST_CASE("restore guard: a blank log allows the restore", "[restore_guard]") {
    Log log;
    CHECK(log.state().next == 0);
    CHECK(log.state().cost == 0);
    CHECK_FALSE(isBlocked(log.state()));
}

TEST_CASE("restore guard: blocks after three attempts that never ended", "[restore_guard]") {
    Log log;
    log.append(ATTEMPT);
    log.append(ATTEMPT);
    CHECK_FALSE(isBlocked(log.state()));  // may be the user unplugging the charger
    log.append(ATTEMPT);
    CHECK(isBlocked(log.state()));

    log.append(ENDED);  // the user picked another voltage
    CHECK_FALSE(isBlocked(log.state()));
    CHECK(log.state().next == 4);
}

TEST_CASE("restore guard: normal boots never block", "[restore_guard]") {
    Log log;
    for (int i = 0; i < 7; i++) {
        log.append(ATTEMPT);
        CHECK_FALSE(isBlocked(log.state()));
        log.append(ENDED);
        CHECK(log.state().cost == 0);
    }
}

TEST_CASE("restore guard: unplugging after the target was reached hardly counts", "[restore_guard]") {
    Log log;
    for (int i = 0; i < 3; i++) {
        log.append(ATTEMPT);
        log.append(REACHED);
        CHECK(log.state().cost == i + 1);
        CHECK_FALSE(isBlocked(log.state()));
    }
    // Two refusals on top reach the limit
    log.append(ATTEMPT);
    CHECK_FALSE(isBlocked(log.state()));
    log.append(ATTEMPT);
    CHECK(isBlocked(log.state()));
    log.append(ENDED);
    CHECK(log.state().cost == 0);
}

TEST_CASE("restore guard: even late power cuts cannot loop forever", "[restore_guard]") {
    uint8_t bytes[64];
    memset(bytes, BLANK, sizeof(bytes));
    int boots = 0;
    while (!isBlocked(scan(bytes, sizeof(bytes))) && boots < 20) {
        bytes[scan(bytes, sizeof(bytes)).next] = ATTEMPT;
        bytes[scan(bytes, sizeof(bytes)).next] = REACHED;
        boots++;
    }
    CHECK(boots == 9);
}

TEST_CASE("restore guard: a REACHED byte without its attempt is ignored", "[restore_guard]") {
    Log log;
    log.append(REACHED);
    CHECK(log.state().cost == 0);
    log.append(ATTEMPT);
    log.append(REACHED);
    log.append(REACHED);
    CHECK(log.state().cost == 1);
}

TEST_CASE("restore guard: full log and foreign data", "[restore_guard]") {
    uint8_t full[8];
    memset(full, ENDED, sizeof(full));
    CHECK(scan(full, sizeof(full)).next == sizeof(full));
    CHECK_FALSE(isBlocked(scan(full, sizeof(full))));

    memset(full, 0x00, sizeof(full));  // garbage never blocks
    CHECK_FALSE(isBlocked(scan(full, sizeof(full))));

    CHECK(hasRoomForAttempt(State{5, 0}, 8));
    CHECK_FALSE(hasRoomForAttempt(State{6, 0}, 8));
    CHECK_FALSE(hasRoomForAttempt(State{8, 0}, 8));

    uint8_t many[300];
    memset(many, ATTEMPT, sizeof(many));  // counter saturates instead of wrapping
    CHECK(scan(many, sizeof(many)).cost == 255);
    CHECK(isBlocked(scan(many, sizeof(many))));
}
