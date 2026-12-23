// Host unit tests for src/utils/voltage_settling.h: when has VBUS arrived at the contract?

#include <snitch/snitch.hpp>

#include "utils/voltage_settling.h"

namespace {

// Feeds a linear VBUS ramp every 10 ms and returns when the voltage first counts as settled.
struct Ramp {
    VoltageSettling v;
    uint32_t now = 1000;

    void hold(uint32_t contract_mv, uint32_t vbus_mv, uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 10, now += 10) v.update(now, contract_mv, vbus_mv);
    }
    // Contract changes at once, VBUS starts after delay_ms and takes ramp_ms.
    uint32_t settledAfter(uint32_t from_mv, uint32_t to_mv, uint32_t delay_ms, uint32_t ramp_ms) {
        for (uint32_t t = 0; t < 5000; t += 10, now += 10) {
            int32_t mv = static_cast<int32_t>(to_mv);
            if (t < delay_ms) {
                mv = static_cast<int32_t>(from_mv);
            } else if (t < delay_ms + ramp_ms) {
                mv = static_cast<int32_t>(from_mv) + (static_cast<int32_t>(to_mv) - static_cast<int32_t>(from_mv)) *
                                                         static_cast<int32_t>(t - delay_ms) / static_cast<int32_t>(ramp_ms);
            }
            v.update(now, to_mv, static_cast<uint32_t>(mv));
            if (v.isSettled(now, to_mv, 250)) return t;
        }
        return 5000;
    }
};

} // namespace

TEST_CASE("VBUS counts as settled only after the ramp has ended", "[voltage_settling]") {
    const uint32_t pairs[][2] = {{5000, 20000}, {20000, 5000}, {20000, 9000}, {28000, 48000},
                                 {36000, 48000}, {40000, 36000}, {48000, 43000}, {36000, 40000}, {20000, 18000}};
    for (const auto& p : pairs) {
        for (uint32_t ramp_ms : {20u, 250u, 600u, 900u}) {
            Ramp r;
            r.hold(p[0], p[0], 500);
            const uint32_t t = r.settledAfter(p[0], p[1], 50, ramp_ms);
            CAPTURE(p[0], p[1], ramp_ms, t);
            CHECK(t >= 50 + ramp_ms);  // Never while it moves
            CHECK(t <= 1500);          // And not much later
        }
    }
}

TEST_CASE("A fast supply is recognised quickly", "[voltage_settling]") {
    Ramp r;
    r.hold(5000, 5000, 500);
    CHECK(r.settledAfter(5000, 20000, 30, 50) <= 400);
}

TEST_CASE("A supply that arrives before the contract is read is not mistaken for a nearby one", "[voltage_settling]") {
    for (uint32_t from_mv : {5000u, 20000u, 28000u, 36000u}) {
        const uint32_t to_mv = from_mv == 5000 ? 20000 : from_mv == 20000 ? 28000 : from_mv == 28000 ? 36000 : 48000;
        Ramp r;
        r.hold(from_mv, from_mv, 500);
        r.hold(from_mv, to_mv, 30);  // VBUS moved, contract not read yet
        CHECK(r.settledAfter(to_mv, to_mv, 0, 10) <= 300);
    }
}

TEST_CASE("A contract reported long after VBUS has arrived does not add a wait", "[voltage_settling]") {
    // The Framework 240 W charger does this at every step
    const uint32_t pairs[][2] = {{5000, 15000}, {5000, 20000}, {20000, 28000}, {28000, 48000}, {48000, 15000}};
    for (const auto& p : pairs) {
        Ramp r;
        r.hold(p[0], p[0], 500);
        r.v.noteRequest(p[1]);
        r.hold(p[0], p[0], 200);
        r.hold(p[0], p[1], 400);
        r.v.noteRequest(p[1]);  // Sent again with the charger's current: still the same transition
        r.hold(p[0], p[1], 100);
        CAPTURE(p[0], p[1]);
        CHECK(r.settledAfter(p[1], p[1], 0, 10) <= 300);
    }
}

TEST_CASE("A request for a nearby voltage waits, even when the contract is reported late", "[voltage_settling]") {
    for (uint32_t adc_error_mv : {0u, 360u}) {
        Ramp r;
        r.hold(20000, 20000, 500);  // Outdated contract: VBUS then rests at 5 V
        r.hold(20000, 5000 + adc_error_mv, 500);
        r.v.noteRequest(5900);
        r.hold(20000, 5000 + adc_error_mv, 200);
        CHECK(r.settledAfter(5000 + adc_error_mv, 5900, 400, 500) >= 900);
    }
}

TEST_CASE("A request made while VBUS moves has no known starting voltage", "[voltage_settling]") {
    // 5 -> 20 V is still ramping when 18 V is requested: 20 V then looks like 18 V
    Ramp r;
    r.hold(0, 5000, 300);
    for (uint32_t mv = 5000; mv < 12000; mv += 500) r.hold(0, mv, 10);
    r.v.noteRequest(18000);
    for (uint32_t mv = 12000; mv < 20000; mv += 500) r.hold(0, mv, 10);
    r.hold(0, 20000, 300);
    CHECK(r.settledAfter(20000, 18000, 400, 50) >= 900);
}

TEST_CASE("The same voltage requested again after CC regulation is a new transition", "[voltage_settling]") {
    Ramp r;
    r.hold(24000, 24000, 500);
    r.v.noteRequest(40000);
    r.hold(24000, 24000, 100);
    r.hold(40000, 40000, 1500);
    for (uint32_t mv = 40000; mv > 36900; mv -= 100) r.hold(mv, mv, 50);
    r.hold(36900, 36900, 500);
    r.v.noteRequest(40000);
    r.hold(36900, 36900, 100);
    CHECK(r.settledAfter(36900, 40000, 400, 100) >= 900);
}

TEST_CASE("A request made before VBUS follows the last contract has no known starting voltage", "[voltage_settling]") {
    Ramp r;
    r.hold(24000, 24000, 500);
    r.v.noteRequest(40000);
    r.hold(24000, 24000, 200);
    r.hold(40000, 24000, 300);  // Contract reported, VBUS still at rest at 24 V
    r.v.noteRequest(36000);
    r.hold(40000, 40000, 200);
    CHECK(r.settledAfter(40000, 36000, 400, 100) >= 900);
}

TEST_CASE("A 5 V request at 5 V does not wait for a transition", "[voltage_settling]") {
    Ramp r;
    r.hold(0, 5000, 500);
    r.v.noteRequest(5000);
    CHECK(r.settledAfter(5000, 5000, 0, 10) <= 300);
}

TEST_CASE("A contract nobody requested is judged by the measured voltage", "[voltage_settling]") {
    Ramp r;
    r.hold(5000, 5000, 500);
    r.v.noteRequest(20000);
    r.hold(20000, 20000, 500);
    r.hold(20000, 9000, 500);  // The charger went to 9 V on its own, then to 9.5 V
    CHECK(r.settledAfter(9000, 9500, 400, 500) >= 900);
}

TEST_CASE("A nearby old voltage needs the full transition time", "[voltage_settling]") {
    Ramp r;
    r.hold(40000, 40000, 500);
    // The supply waits 600 ms before it moves: 40 V looks steady and close to 36 V meanwhile
    CHECK(r.settledAfter(40000, 36000, 600, 100) >= 1000);
}

TEST_CASE("Without a previous contract, VBUS starts from 5 V", "[voltage_settling]") {
    for (uint32_t adc_error_mv : {0u, 360u}) {
        for (uint32_t to_mv : {4500u, 5600u, 5900u}) {
            Ramp r;
            r.hold(0, 5000 + adc_error_mv, 500);
            CAPTURE(adc_error_mv, to_mv);
            CHECK(r.settledAfter(5000 + adc_error_mv, to_mv, 400, 500) >= 900);
        }
        Ramp same;
        same.hold(0, 5000 + adc_error_mv, 500);
        CHECK(same.settledAfter(5000 + adc_error_mv, 5000, 5000, 10) <= 300);  // 5 V contract: nothing moves
    }
}

TEST_CASE("An outdated previous contract is not trusted", "[voltage_settling]") {
    Ramp r;
    r.hold(20000, 5000, 500);  // 20 V was announced, but VBUS has stayed at 5 V
    CHECK(r.settledAfter(5000, 5900, 400, 500) >= 900);
}

TEST_CASE("Tuning steps and ADC errors do not restart the wait", "[voltage_settling]") {
    Ramp r;
    r.hold(9000, 9400, 500);  // ADC 4 % off
    CHECK(r.v.isSettled(r.now, 9000, 250));
    r.v.update(r.now, 9040, 9440);
    CHECK(r.v.isSettled(r.now, 9040, 250));
}

TEST_CASE("No contract, another contract or a wrong voltage is never settled", "[voltage_settling]") {
    Ramp r;
    CHECK_FALSE(r.v.isSettled(r.now, 5000, 0));
    r.hold(0, 5000, 500);
    CHECK_FALSE(r.v.isSettled(r.now, 0, 0));
    r.hold(20000, 5000, 3000);
    CHECK_FALSE(r.v.isSettled(r.now, 20000, 250));
    CHECK(r.v.msAtContract(r.now, 20000) >= 2900);
    CHECK(r.v.msAtContract(r.now, 28000) == 0);  // Read since the last update
    r.hold(20000, 20000, 500);
    CHECK(r.v.isSettled(r.now, 20000, 250));
    CHECK_FALSE(r.v.isSettled(r.now, 28000, 250));  // Contract changed since the last update
    r.hold(0, 20000, 10);                           // One failed read restarts the window
    r.hold(20000, 20000, 100);
    CHECK_FALSE(r.v.isSettled(r.now, 20000, 250));
}
