// Host unit tests for the pure USB-PD domain logic in src/logic/pd_diagnostics.h.
// These exercise the real production functions (no re-implementation) via Snitch.

#include <snitch/snitch.hpp>

#include <string>

#include "logic/pd_diagnostics.h"

using namespace PdDiagnostics;

namespace {

// Convenience builders for the PDO struct (fields, in order):
//   { voltage_mv, max_current_ma, is_pps, is_avs, min_voltage_mv, max_current_9_15_ma }
TPS26750_SourceCapability fixedPdo(uint32_t v_mv, uint32_t i_ma) {
    return TPS26750_SourceCapability{v_mv, i_ma, false, false, 0, 0};
}
TPS26750_SourceCapability ppsPdo(uint32_t max_v_mv, uint32_t min_v_mv, uint32_t i_ma) {
    return TPS26750_SourceCapability{max_v_mv, i_ma, true, false, min_v_mv, 0};
}
TPS26750_SourceCapability avsPdo(uint32_t max_v_mv, uint32_t min_v_mv, uint32_t i_ma) {
    return TPS26750_SourceCapability{max_v_mv, i_ma, false, true, min_v_mv, 0};
}

}  // namespace

// ============================================================================
// powerWatts
// ============================================================================
TEST_CASE("powerWatts: integer watts, truncated", "[pd_diag]") {
    CHECK(powerWatts(20000, 3000) == 60);   // 60.0 W
    CHECK(powerWatts(21000, 3000) == 63);   // 63.0 W
    CHECK(powerWatts(15000, 3000) == 45);   // 45.0 W
    CHECK(powerWatts(5000, 900) == 4);      // 4.5 W -> truncates to 4
    CHECK(powerWatts(0, 5000) == 0);
}

// ============================================================================
// getVendorBrandName
// ============================================================================
TEST_CASE("getVendorBrandName: known VIDs and fallback", "[pd_diag]") {
    CHECK(std::string(getVendorBrandName(USB_VID_FRAMEWORK)) == "Framework");
    CHECK(std::string(getVendorBrandName(USB_VID_ANKER)) == "Anker");
    CHECK(std::string(getVendorBrandName(USB_VID_APPLE)) == "Apple");
    CHECK(std::string(getVendorBrandName(USB_VID_SAMSUNG)) == "Samsung");
    CHECK(std::string(getVendorBrandName(USB_VID_LENOVO)) == "Lenovo");
    CHECK(std::string(getVendorBrandName(0x0000)) == "Unknown");
    CHECK(std::string(getVendorBrandName(0xFFFF)) == "Unknown");
}

// ============================================================================
// copyStringTruncated
// ============================================================================
TEST_CASE("copyStringTruncated: truncates and null-terminates", "[pd_diag]") {
    char buf[4];

    SECTION("fits") {
        copyStringTruncated(buf, sizeof(buf), "ab");
        CHECK(std::string(buf) == "ab");
    }
    SECTION("truncates to dest_len-1") {
        copyStringTruncated(buf, sizeof(buf), "abcdef");
        CHECK(std::string(buf) == "abc");  // 3 chars + NUL
    }
    SECTION("null src clears") {
        buf[0] = 'x';
        copyStringTruncated(buf, sizeof(buf), nullptr);
        CHECK(buf[0] == '\0');
    }
    SECTION("zero-length dest is a no-op (no write)") {
        char guard = 'Z';
        copyStringTruncated(&guard, 0, "abc");
        CHECK(guard == 'Z');
    }
}

// ============================================================================
// sourceCapabilityMatchesSavedType
// ============================================================================
TEST_CASE("sourceCapabilityMatchesSavedType: type gating", "[pd_diag]") {
    auto fixed = fixedPdo(9000, 3000);
    auto pps   = ppsPdo(21000, 3300, 3000);
    auto avs   = avsPdo(20000, 9000, 5000);

    CHECK(sourceCapabilityMatchesSavedType(fixed, SavedStartupContractType::FIXED));
    CHECK_FALSE(sourceCapabilityMatchesSavedType(fixed, SavedStartupContractType::PPS));

    CHECK(sourceCapabilityMatchesSavedType(pps, SavedStartupContractType::PPS));
    CHECK(sourceCapabilityMatchesSavedType(avs, SavedStartupContractType::AVS));

    // UNKNOWN (legacy saves) matches anything; NONE matches nothing.
    CHECK(sourceCapabilityMatchesSavedType(fixed, SavedStartupContractType::UNKNOWN));
    CHECK(sourceCapabilityMatchesSavedType(pps, SavedStartupContractType::UNKNOWN));
    CHECK_FALSE(sourceCapabilityMatchesSavedType(fixed, SavedStartupContractType::NONE));
    CHECK_FALSE(sourceCapabilityMatchesSavedType(avs, SavedStartupContractType::NONE));
}

// ============================================================================
// findBestStartupMatch
// ============================================================================
TEST_CASE("findBestStartupMatch: exact fixed match wins with diff 0", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        fixedPdo(9000, 3000),
        fixedPdo(15000, 3000),
    };
    SavedStartupContractSnapshot snap{SavedStartupContractType::FIXED, -1, 9000, 9000, 9000};

    auto r = findBestStartupMatch(snap, pdos, 3, 9000, /*same_type_only=*/true);
    REQUIRE(r.valid);
    CHECK(r.pdo_index == 1);
    CHECK(r.requested_voltage_mv == 9000);
    CHECK(r.diff_mv == 0);
}

TEST_CASE("findBestStartupMatch: PPS candidate is clamped and 20mV step-aligned", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {ppsPdo(21000, 3300, 3000)};
    SavedStartupContractSnapshot snap{SavedStartupContractType::PPS, -1, 9050, 3300, 21000};

    auto r = findBestStartupMatch(snap, pdos, 1, 9050, true);
    REQUIRE(r.valid);
    CHECK(r.pdo_index == 0);
    CHECK(r.requested_voltage_mv == 9040);  // alignDown(9050, 20)
    CHECK(r.diff_mv == 10);
}

TEST_CASE("findBestStartupMatch: PPS target below range clamps up to min", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {ppsPdo(21000, 5000, 3000)};
    SavedStartupContractSnapshot snap{SavedStartupContractType::PPS, -1, 3300, 5000, 21000};

    auto r = findBestStartupMatch(snap, pdos, 1, 3300, true);
    REQUIRE(r.valid);
    CHECK(r.requested_voltage_mv == 5000);          // clamped to min, already 20mV-aligned
    CHECK(r.diff_mv == (5000 - 3300));
}

TEST_CASE("findBestStartupMatch: AVS candidate step-aligned to 100mV", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {avsPdo(20000, 9000, 5000)};
    SavedStartupContractSnapshot snap{SavedStartupContractType::AVS, -1, 15050, 9000, 20000};

    auto r = findBestStartupMatch(snap, pdos, 1, 15050, true);
    REQUIRE(r.valid);
    CHECK(r.requested_voltage_mv == 15000);  // alignDown(15050, 100)
    CHECK(r.diff_mv == 50);
}

TEST_CASE("findBestStartupMatch: same_type_only skips mismatched PDOs", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        ppsPdo(21000, 3300, 3000),   // index 0, wrong type
        fixedPdo(9000, 3000),        // index 1, the only FIXED
    };
    SavedStartupContractSnapshot snap{SavedStartupContractType::FIXED, -1, 9000, 9000, 9000};

    auto r = findBestStartupMatch(snap, pdos, 2, 9000, /*same_type_only=*/true);
    REQUIRE(r.valid);
    CHECK(r.pdo_index == 1);

    // With same_type_only=false the PPS at index 0 is considered too; it can be
    // clamped to exactly 9000 (diff 0) and, being first, wins the tie.
    auto r2 = findBestStartupMatch(snap, pdos, 2, 9000, /*same_type_only=*/false);
    REQUIRE(r2.valid);
    CHECK(r2.pdo_index == 0);
    CHECK(r2.diff_mv == 0);
}

TEST_CASE("findBestStartupMatch: no candidates -> invalid", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {ppsPdo(21000, 3300, 3000)};
    SavedStartupContractSnapshot snap{SavedStartupContractType::FIXED, -1, 9000, 9000, 9000};

    auto r = findBestStartupMatch(snap, pdos, 1, 9000, /*same_type_only=*/true);
    CHECK_FALSE(r.valid);
    CHECK(r.pdo_index == -1);
}

// ============================================================================
// decodeManufacturerInfoResponse
// ============================================================================
TEST_CASE("decodeManufacturerInfoResponse: decodes VID/PID little-endian", "[pd_diag]") {
    // Framework VID 0x32AC, PID 0x0010
    const uint8_t resp[] = {0xAC, 0x32, 0x10, 0x00};
    uint16_t vid = 0, pid = 0;
    char name[32];

    bool ok = decodeManufacturerInfoResponse(resp, sizeof(resp), vid, pid, name, sizeof(name));
    CHECK(ok);
    CHECK(vid == 0x32AC);
    CHECK(pid == 0x0010);
    // Empty name payload -> falls back to brand name for the VID.
    CHECK(std::string(name) == "Framework");
}

TEST_CASE("decodeManufacturerInfoResponse: trims leading/trailing spaces", "[pd_diag]") {
    const uint8_t resp[] = {0x00, 0x00, 0x00, 0x00, ' ', ' ', 'H', 'i', ' ', ' '};
    uint16_t vid = 1, pid = 1;
    char name[32];

    bool ok = decodeManufacturerInfoResponse(resp, sizeof(resp), vid, pid, name, sizeof(name));
    CHECK_FALSE(ok);  // VID is zero
    CHECK(std::string(name) == "Hi");
}

TEST_CASE("decodeManufacturerInfoResponse: sanitizes non-printable bytes", "[pd_diag]") {
    const uint8_t resp[] = {0x10, 0x00, 0x00, 0x00, 'A', 0x01, 'B', 0x7F};
    uint16_t vid = 0, pid = 0;
    char name[32];

    decodeManufacturerInfoResponse(resp, sizeof(resp), vid, pid, name, sizeof(name));
    CHECK(std::string(name) == "A.B.");  // 0x01 and 0x7F -> '.'
}

TEST_CASE("decodeManufacturerInfoResponse: short response is rejected", "[pd_diag]") {
    const uint8_t resp[] = {0x10, 0x00};
    uint16_t vid = 9, pid = 9;
    char name[8] = "seed";

    bool ok = decodeManufacturerInfoResponse(resp, sizeof(resp), vid, pid, name, sizeof(name));
    CHECK_FALSE(ok);
    CHECK(vid == 0);
    CHECK(pid == 0);
    CHECK(name[0] == '\0');
}

TEST_CASE("decodeManufacturerInfoResponse: name truncated to buffer", "[pd_diag]") {
    const uint8_t resp[] = {0x10, 0x00, 0x00, 0x00, 'A', 'B', 'C', 'D', 'E'};
    uint16_t vid = 0, pid = 0;
    char name[4];  // room for 3 chars + NUL

    decodeManufacturerInfoResponse(resp, sizeof(resp), vid, pid, name, sizeof(name));
    CHECK(std::string(name) == "ABC");
}

// ============================================================================
// inferDetectedCableRating
// ============================================================================
TEST_CASE("inferDetectedCableRating: EPR rail implies EPR-capable cable", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        fixedPdo(28000, 5000),  // >21V
    };
    CHECK(inferDetectedCableRating(pdos, 2) == DetectedCableRating::EPR_CAPABLE);
}

TEST_CASE("inferDetectedCableRating: fixed rail over 3A implies 5A cable", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        fixedPdo(20000, 5000),  // >3A fixed
    };
    CHECK(inferDetectedCableRating(pdos, 2) == DetectedCableRating::CAPABLE_5A);
}

TEST_CASE("inferDetectedCableRating: programmable >3A trusted only above 60W", "[pd_diag]") {
    // Fixed rails stay <=3A but prove >60W (21V*3A = 63W); PPS advertises >3A.
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(21000, 3000),        // 63W, exactly 3A
        ppsPdo(21000, 3300, 5000),    // programmable >3A
    };
    CHECK(inferDetectedCableRating(pdos, 2) == DetectedCableRating::CAPABLE_5A);
}

TEST_CASE("inferDetectedCableRating: 60W cap, no >3A path -> standard 3A", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        fixedPdo(20000, 3000),  // exactly 60W, 3A
    };
    CHECK(inferDetectedCableRating(pdos, 2) == DetectedCableRating::STANDARD_3A);
}

TEST_CASE("inferDetectedCableRating: below 60W -> rating unobservable", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        fixedPdo(15000, 3000),  // 45W
    };
    CHECK(inferDetectedCableRating(pdos, 2) == DetectedCableRating::UNKNOWN_CHARGER_LIMIT);
}

// ============================================================================
// inferPdRevision — PDO-shape -> PD-revision badge string
// ============================================================================
TEST_CASE("inferPdRevision: no PDOs -> empty string", "[pd_diag]") {
    CHECK(std::string(inferPdRevision(nullptr, 0)) == "");
    TPS26750_SourceCapability none[1] = {};
    CHECK(std::string(inferPdRevision(none, 0)) == "");
}

TEST_CASE("inferPdRevision: fixed-only source -> PD2.0", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        fixedPdo(9000, 3000),
        fixedPdo(15000, 3000),
        fixedPdo(20000, 3000),
    };
    CHECK(std::string(inferPdRevision(pdos, 4)) == "PD2.0");
}

TEST_CASE("inferPdRevision: PPS present (no AVS) -> PD3.0", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        fixedPdo(9000, 3000),
        ppsPdo(21000, 3300, 3000),
    };
    CHECK(std::string(inferPdRevision(pdos, 3)) == "PD3.0");
}

TEST_CASE("inferPdRevision: SPR AVS (9V floor) -> PD3.2", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        ppsPdo(21000, 3300, 3000),
        avsPdo(20000, 9000, 5000),  // SPR AVS: min == 9000
    };
    CHECK(std::string(inferPdRevision(pdos, 3)) == "PD3.2");
}

TEST_CASE("inferPdRevision: EPR AVS (floor above 9V) -> PD3.1", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        avsPdo(48000, 15000, 5000),  // EPR AVS: min != 9000
    };
    CHECK(std::string(inferPdRevision(pdos, 2)) == "PD3.1");
}

TEST_CASE("inferPdRevision: more than 7 PDOs implies EPR -> PD3.1", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),  fixedPdo(9000, 3000),  fixedPdo(12000, 3000),
        fixedPdo(15000, 3000), fixedPdo(20000, 5000), fixedPdo(28000, 5000),
        fixedPdo(36000, 5000), fixedPdo(48000, 5000),  // 8 PDOs
    };
    CHECK(std::string(inferPdRevision(pdos, 8)) == "PD3.1");
}

TEST_CASE("inferPdRevision: SPR AVS outranks EPR AVS (PD3.2 wins)", "[pd_diag]") {
    // A source advertising both an SPR AVS and an EPR AVS is a PD 3.2 supply.
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        avsPdo(20000, 9000, 5000),   // SPR AVS
        avsPdo(48000, 15000, 5000),  // EPR AVS
    };
    CHECK(std::string(inferPdRevision(pdos, 3)) == "PD3.2");
}

TEST_CASE("inferPdRevision: EPR AVS outranks PPS (PD3.1 wins)", "[pd_diag]") {
    TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),
        ppsPdo(21000, 3300, 3000),
        avsPdo(48000, 15000, 5000),  // EPR AVS
    };
    CHECK(std::string(inferPdRevision(pdos, 3)) == "PD3.1");
}

// ============================================================================
// EPR safe-exit decisions
// ============================================================================
TEST_CASE("needsEprExit: only when in EPR and target is SPR", "[pd_diag]") {
    // Active already in SPR range -> never needs the exit dance.
    CHECK_FALSE(needsEprExit(20000, 5000, false));
    CHECK_FALSE(needsEprExit(15000, 12000, true));

    // Active in EPR (>20V), PPS target is always SPR -> needs exit.
    CHECK(needsEprExit(28000, 9000, true));

    // Active in EPR, fixed/AVS target within SPR -> needs exit.
    CHECK(needsEprExit(48000, 20000, false));
    CHECK(needsEprExit(28000, 5000, false));

    // Active in EPR, target stays in EPR -> no exit needed.
    CHECK_FALSE(needsEprExit(48000, 28000, false));
}

TEST_CASE("isSafeEprExitPossible: needs an EPR AVS APDO reaching into SPR", "[pd_diag]") {
    SECTION("EPR AVS with SPR-reachable floor") {
        TPS26750_SourceCapability pdos[] = {
            fixedPdo(5000, 3000),
            avsPdo(48000, 15000, 5000),  // min 15V <= 20V < max 48V
        };
        CHECK(isSafeEprExitPossible(pdos, 2));
    }
    SECTION("EPR AVS whose floor is still above SPR boundary") {
        TPS26750_SourceCapability pdos[] = {
            avsPdo(48000, 21000, 5000),  // min 21V > 20V -> cannot reach SPR
        };
        CHECK_FALSE(isSafeEprExitPossible(pdos, 1));
    }
    SECTION("SPR AVS only (max not above boundary)") {
        TPS26750_SourceCapability pdos[] = {
            avsPdo(20000, 9000, 5000),   // max == boundary, not > boundary
        };
        CHECK_FALSE(isSafeEprExitPossible(pdos, 1));
    }
    SECTION("no AVS at all") {
        TPS26750_SourceCapability pdos[] = { fixedPdo(48000, 5000) };
        CHECK_FALSE(isSafeEprExitPossible(pdos, 1));
    }
}

TEST_CASE("findAvsSafeVoltage: picks lowest reachable floor, step-aligned", "[pd_diag]") {
    SECTION("lowest floor wins, already step-aligned") {
        TPS26750_SourceCapability pdos[] = {
            avsPdo(48000, 18000, 5000),
            avsPdo(48000, 15000, 4000),  // lower floor -> chosen
        };
        AvsSafeVoltageResult r = findAvsSafeVoltage(pdos, 2);
        CHECK(r.valid);
        CHECK(r.pdo_index == 1);
        CHECK(r.voltage_mv == 15000);   // 15000 already a multiple of 100mV
        CHECK(r.current_ma == 4000);
    }
    SECTION("floor rounded up to the AVS step") {
        TPS26750_SourceCapability pdos[] = {
            avsPdo(48000, 15050, 5000),  // 15050 -> aligned up to 15100
        };
        AvsSafeVoltageResult r = findAvsSafeVoltage(pdos, 1);
        CHECK(r.valid);
        CHECK(r.voltage_mv == 15100);
    }
    SECTION("no reachable APDO -> invalid") {
        TPS26750_SourceCapability pdos[] = {
            avsPdo(48000, 21000, 5000),  // floor above SPR boundary
            fixedPdo(28000, 5000),
        };
        AvsSafeVoltageResult r = findAvsSafeVoltage(pdos, 2);
        CHECK_FALSE(r.valid);
        CHECK(r.pdo_index == -1);
    }
}

// ============================================================================
// eprExitStep — the EPR safe-exit sequencing FSM
// ============================================================================
// Helpers to make the intent of each transition obvious.
static EprExitStep waiting(EprExitStage s) { return eprExitStep(s, false, false, false); }
static EprExitStep succeeded(EprExitStage s) { return eprExitStep(s, true, false, false); }
static EprExitStep failed(EprExitStage s) { return eprExitStep(s, false, true, false); }
static EprExitStep timedOut(EprExitStage s) { return eprExitStep(s, false, false, true); }

TEST_CASE("eprExitStep: NONE is inert", "[pd_diag][epr_fsm]") {
    // Not in a sequence: no transition, no action, regardless of inputs.
    EprExitStep s = eprExitStep(EprExitStage::NONE, true, false, false);
    CHECK(s.next == EprExitStage::NONE);
    CHECK(s.action == EprExitAction::NONE);
}

TEST_CASE("eprExitStep: happy path advances one step per success", "[pd_diag][epr_fsm]") {
    EprExitStep s1 = succeeded(EprExitStage::STEPPING_DOWN);
    CHECK(s1.next == EprExitStage::REQUESTING_5V);
    CHECK(s1.action == EprExitAction::REQUEST_5V);

    EprExitStep s2 = succeeded(EprExitStage::REQUESTING_5V);
    CHECK(s2.next == EprExitStage::REQUESTING_TARGET);
    CHECK(s2.action == EprExitAction::REQUEST_TARGET);

    EprExitStep s3 = succeeded(EprExitStage::REQUESTING_TARGET);
    CHECK(s3.next == EprExitStage::NONE);
    CHECK(s3.action == EprExitAction::DONE);
}

TEST_CASE("eprExitStep: in-flight negotiation holds the stage", "[pd_diag][epr_fsm]") {
    for (EprExitStage st : {EprExitStage::STEPPING_DOWN, EprExitStage::REQUESTING_5V,
                            EprExitStage::REQUESTING_TARGET}) {
        EprExitStep s = waiting(st);
        CHECK(s.next == st);                    // no change
        CHECK(s.action == EprExitAction::NONE);
    }
}

TEST_CASE("eprExitStep: negotiation failure aborts from any stage", "[pd_diag][epr_fsm]") {
    for (EprExitStage st : {EprExitStage::STEPPING_DOWN, EprExitStage::REQUESTING_5V,
                            EprExitStage::REQUESTING_TARGET}) {
        EprExitStep s = failed(st);
        CHECK(s.next == EprExitStage::NONE);
        CHECK(s.action == EprExitAction::ABORT_FAILED);
    }
}

TEST_CASE("eprExitStep: whole-sequence timeout aborts from any stage", "[pd_diag][epr_fsm]") {
    for (EprExitStage st : {EprExitStage::STEPPING_DOWN, EprExitStage::REQUESTING_5V,
                            EprExitStage::REQUESTING_TARGET}) {
        EprExitStep s = timedOut(st);
        CHECK(s.next == EprExitStage::NONE);
        CHECK(s.action == EprExitAction::ABORT_TIMEOUT);
    }
}

TEST_CASE("eprExitStep: timeout wins over a same-loop success", "[pd_diag][epr_fsm]") {
    // Precedence must match PdManager::update(): the deadline check comes first.
    EprExitStep s = eprExitStep(EprExitStage::STEPPING_DOWN, /*success*/ true,
                                /*failed*/ false, /*timed_out*/ true);
    CHECK(s.next == EprExitStage::NONE);
    CHECK(s.action == EprExitAction::ABORT_TIMEOUT);
}

TEST_CASE("eprExitStep: failure wins over success", "[pd_diag][epr_fsm]") {
    EprExitStep s = eprExitStep(EprExitStage::REQUESTING_5V, /*success*/ true,
                                /*failed*/ true, /*timed_out*/ false);
    CHECK(s.next == EprExitStage::NONE);
    CHECK(s.action == EprExitAction::ABORT_FAILED);
}

TEST_CASE("eprExitStep: a full clean run ends at NONE/DONE", "[pd_diag][epr_fsm]") {
    // Drive the FSM the way PdManager does: advance on each success.
    EprExitStage stage = EprExitStage::STEPPING_DOWN;
    stage = succeeded(stage).next;  // -> REQUESTING_5V
    stage = succeeded(stage).next;  // -> REQUESTING_TARGET
    EprExitStep last = succeeded(stage);
    CHECK(last.next == EprExitStage::NONE);
    CHECK(last.action == EprExitAction::DONE);
}

// ============================================================================
// EPR PDO classification
// ============================================================================
TEST_CASE("isEprPdo: PPS and SPR AVS are never EPR", "[pd_diag][epr]") {
    CHECK_FALSE(isEprPdo(fixedPdo(20000, 5000)));
    CHECK_FALSE(isEprPdo(ppsPdo(21000, 5000, 5000)));   // above 20 V but still SPR
    CHECK_FALSE(isEprPdo(avsPdo(20000, 9000, 5000)));   // SPR AVS
    CHECK(isEprPdo(fixedPdo(28000, 5000)));
    CHECK(isEprPdo(fixedPdo(48000, 5000)));
    CHECK(isEprPdo(avsPdo(28000, 15000, 5000)));
}

TEST_CASE("hasEprPdos: a 21 V PPS charger is not EPR", "[pd_diag][epr]") {
    const TPS26750_SourceCapability spr[] = {
        fixedPdo(5000, 3000), fixedPdo(20000, 5000), ppsPdo(21000, 5000, 5000)};
    CHECK_FALSE(hasEprPdos(spr, 3));
    CHECK_FALSE(hasEprPdos(spr, 0));

    const TPS26750_SourceCapability epr[] = {fixedPdo(5000, 3000), fixedPdo(28000, 5000)};
    CHECK(hasEprPdos(epr, 2));
}

// ============================================================================
// EPR entry stepping
// ============================================================================
TEST_CASE("nextEprEntryStep: climbs 5 -> 20 -> 28 -> 48 V", "[pd_diag][epr]") {
    const TPS26750_SourceCapability pdos[] = {
        fixedPdo(5000, 3000),  fixedPdo(9000, 3000),  fixedPdo(15000, 3000), fixedPdo(20000, 5000),
        ppsPdo(21000, 5000, 5000), fixedPdo(28000, 5000), fixedPdo(36000, 5000), fixedPdo(48000, 5000),
        avsPdo(48000, 15000, 5000)};
    const uint8_t n = 9;

    CHECK(nextEprEntryStep(5000, false, 48000, pdos, n) == 3);
    CHECK(nextEprEntryStep(9000, false, 36000, pdos, n) == 3);
    CHECK(nextEprEntryStep(20000, false, 48000, pdos, n) == 5);
    CHECK(nextEprEntryStep(19950, false, 48000, pdos, n) == 5);  // within tolerance of 20 V
    CHECK(nextEprEntryStep(28000, false, 48000, pdos, n) == -1); // in EPR: direct
    CHECK(nextEprEntryStep(20000, false, 28000, pdos, n) == -1); // lowest EPR is the target

    // A PPS contract above 20 V is still SPR and must go through 20 V fixed.
    CHECK(nextEprEntryStep(21000, true, 48000, pdos, n) == 3);

    // SPR targets never need a climb.
    CHECK(nextEprEntryStep(5000, false, 20000, pdos, n) == -1);
}

TEST_CASE("supplyRange: an outdated contract is not trusted alone", "[pd_diag][epr]") {
    // Contract up to date, ADC error up to 7 %
    for (uint32_t mv : {5000u, 20000u, 28000u, 48000u}) {
        for (uint32_t percent : {93u, 100u, 107u}) {
            const SupplyRange r = supplyRange(mv, 0, mv * percent / 100);
            CHECK(r.min_mv == mv);
            CHECK(needsEprExit(r.max_mv, 5000, false) == (mv > 20000));
        }
    }
    CHECK(supplyRange(21000, 0, 22500).max_mv == 21000);  // PPS read 7 % too high

    // 20 -> 5 V: requested, then done but still reported as 20 V
    CHECK(supplyRange(20000, 5000, 20000).min_mv == 5000);
    CHECK(supplyRange(20000, 0, 5300).min_mv == 5300);

    // 20 -> 28 V: requested, then done but still reported as 20 V
    CHECK(supplyRange(20000, 28000, 20000).max_mv == 28000);
    CHECK(supplyRange(20000, 0, 26100).max_mv == 26100);
    CHECK(supplyRange(20000, 28000, 20000).min_mv == 20000);
}

TEST_CASE("nextEprEntryStep: falls through when steps are missing", "[pd_diag][epr]") {
    CHECK(nextEprEntryStep(5000, false, 48000, nullptr, 0) == -1);

    const TPS26750_SourceCapability no_20v[] = {
        fixedPdo(5000, 3000), fixedPdo(15000, 3000), fixedPdo(28000, 5000), fixedPdo(48000, 5000)};
    CHECK(nextEprEntryStep(5000, false, 48000, no_20v, 4) == 1);
    CHECK(nextEprEntryStep(15000, false, 48000, no_20v, 4) == 2);

    const TPS26750_SourceCapability only_48v[] = {fixedPdo(5000, 3000), fixedPdo(48000, 5000)};
    CHECK(nextEprEntryStep(5000, false, 48000, only_48v, 2) == -1);
}

TEST_CASE("isPlausibleSourceList rejects corrupted reads", "[pd_diagnostics]") {
    auto fixed = [](uint32_t mv, uint32_t ma) {
        TPS26750_SourceCapability p{};
        p.voltage_mv = mv;
        p.max_current_ma = ma;
        return p;
    };
    TPS26750_SourceCapability avs{};
    avs.is_avs = true;
    avs.min_voltage_mv = 15000;
    avs.voltage_mv = 48000;
    avs.max_current_ma = 5000;

    const TPS26750_SourceCapability real[] = {fixed(5000, 3000), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 5000),
                                              fixed(28000, 5000), fixed(36000, 5000), fixed(48000, 5000), avs};
    CHECK(isPlausibleSourceList(real, 8));
    CHECK(isPlausibleSourceList(real, 1));  // 5 V only, like a computer port

    // Read from a TPS26750 left in the middle of an I2C transfer: no 5 V, 29.45 V fixed
    const TPS26750_SourceCapability garbage[] = {fixed(29450, 2550), fixed(1650, 990)};
    CHECK_FALSE(isPlausibleSourceList(garbage, 2));
    CHECK_FALSE(isPlausibleSourceList(garbage + 1, 1));

    // Slightly out of specification, but usable
    const TPS26750_SourceCapability odd[] = {fixed(5100, 3000), fixed(12000, 3000), fixed(24000, 5000)};
    CHECK(isPlausibleSourceList(odd, 3));

    avs.voltage_mv = 51100;
    const TPS26750_SourceCapability too_high[] = {fixed(5000, 3000), avs};
    CHECK_FALSE(isPlausibleSourceList(too_high, 2));
    CHECK_FALSE(isPlausibleSourceList(real, 0));
}
