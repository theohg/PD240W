#ifndef VOLTAGE_SETTLING_H
#define VOLTAGE_SETTLING_H

#include <cstdint>

/// Tells whether the measured VBUS has arrived at the voltage of the active contract.
/// A contract is reported when the charger accepts it, before VBUS moves. VBUS must be close
/// to the contract AND have stopped moving. Pure logic, no hardware access.
class VoltageSettling {
public:
    // Close to the contract: wider than the ADC error, so it cannot tell nearby voltages apart.
    static constexpr uint32_t BAND_PERCENT = 12;
    // Contracts closer than this need the full transition time: with the ADC error, the old
    // voltage could pass for the new one.
    static constexpr uint32_t NEARBY_PERCENT = 20;
    // Stopped moving: largest spread allowed inside the observation window.
    static constexpr uint32_t STABLE_SPREAD_PERMILLE = 15;
    static constexpr uint32_t STABLE_SPREAD_MIN_MV = 150;
    // A smaller contract change (auto tuning, keep-alive) does not start a new transition.
    static constexpr uint32_t SMALL_CHANGE_PERCENT = 2;
    // Longest supply transition
    static constexpr uint32_t MAX_TRANSITION_MS = 1000;

    /// @param contract_mv Active contract, 0 when there is none.
    void update(uint32_t now_ms, uint32_t contract_mv, uint32_t vbus_mv) {
        if (!_started) {
            _started = true;
            _changed_ms = now_ms;
        }
        if (contract_mv == 0) {
            _steady = false;
            return;
        }
        if (contract_mv != _contract_mv) {
            if (_contract_mv == 0 || distance(contract_mv, _contract_mv) * 100 > _contract_mv * SMALL_CHANGE_PERCENT) {
                _nearby = _contract_mv != 0 &&
                          distance(contract_mv, _contract_mv) * 100 <= contract_mv * NEARBY_PERCENT;
                _changed_ms = now_ms;
                _steady = false;
            }
            _contract_mv = contract_mv;
        }
        if (!inBand(contract_mv, vbus_mv)) {
            _steady = false;
            return;
        }
        if (_steady) {
            if (vbus_mv < _min_mv) _min_mv = vbus_mv;
            if (vbus_mv > _max_mv) _max_mv = vbus_mv;
            uint32_t spread_mv = contract_mv * STABLE_SPREAD_PERMILLE / 1000;
            if (spread_mv < STABLE_SPREAD_MIN_MV) spread_mv = STABLE_SPREAD_MIN_MV;
            if (_max_mv - _min_mv <= spread_mv) {
                return;
            }
        }
        // Start of a new observation window
        _steady = true;
        _steady_ms = now_ms;
        _min_mv = vbus_mv;
        _max_mv = vbus_mv;
    }

    /// @return true when VBUS has been steady at @p contract_mv for @p stable_ms.
    bool isSettled(uint32_t now_ms, uint32_t contract_mv, uint32_t stable_ms) const {
        return contract_mv != 0 && contract_mv == _contract_mv && _steady && now_ms - _steady_ms >= stable_ms &&
               (!_nearby || now_ms - _changed_ms >= MAX_TRANSITION_MS);
    }

    /// Time since the contract last moved to another voltage, or since the first update.
    uint32_t msSinceChange(uint32_t now_ms) const { return _started ? now_ms - _changed_ms : 0; }

private:
    static uint32_t distance(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }
    static bool inBand(uint32_t contract_mv, uint32_t vbus_mv) {
        return distance(contract_mv, vbus_mv) * 100 <= contract_mv * BAND_PERCENT;
    }

    bool _started = false;
    bool _steady = false;
    bool _nearby = false;        // The previous contract was close to the current one
    uint32_t _contract_mv = 0;   // Last valid contract
    uint32_t _changed_ms = 0;
    uint32_t _steady_ms = 0;
    uint32_t _min_mv = 0;
    uint32_t _max_mv = 0;
};

#endif // VOLTAGE_SETTLING_H
