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
    // Voltages closer than this need the full transition time: with the ADC error, the old
    // one could pass for the new one.
    static constexpr uint32_t NEARBY_PERCENT = 20;
    // Stopped moving: largest spread allowed inside the observation window.
    static constexpr uint32_t STABLE_SPREAD_PERMILLE = 15;
    static constexpr uint32_t STABLE_SPREAD_MIN_MV = 150;
    // A smaller contract change (auto tuning, keep-alive) does not start a new transition.
    static constexpr uint32_t SMALL_CHANGE_PERCENT = 2;
    // VBUS without any contract
    static constexpr uint32_t DEFAULT_VBUS_MV = 5000;
    // VBUS that has not moved for this long was at rest
    static constexpr uint32_t REST_MS = 100;
    // Longest supply transition
    static constexpr uint32_t MAX_TRANSITION_MS = 1000;

    /// Call when a voltage is requested. Chargers can report a contract after VBUS has already
    /// moved: only the voltage before the request tells whether the two can be confused.
    void noteRequest(uint32_t requested_mv) {
        if (_request_mv != 0 && distance(requested_mv, _request_mv) * 100 <= _request_mv * SMALL_CHANGE_PERCENT) {
            return;  // Same request again: VBUS may already follow the first one
        }
        // Only a voltage at rest, with no other change on its way, is a known starting point
        const bool known = _at_rest && inBand(_contract_mv != 0 ? _contract_mv : DEFAULT_VBUS_MV, _rest_mv) &&
                           (_request_mv == 0 || _answered);
        _request_mv = requested_mv;
        _answered = false;
        _before_request_mv = known ? _rest_mv : 0;
    }

    /// @param contract_mv Active contract, 0 when there is none.
    void update(uint32_t now_ms, uint32_t contract_mv, uint32_t vbus_mv) {
        if (!_started) {
            _started = true;
            _changed_ms = now_ms;
        }
        trackRest(now_ms, vbus_mv);
        if (contract_mv == 0) {
            _contract_mv = 0;
            _steady = false;
            return;
        }
        trackRequest(contract_mv);
        if (contract_mv != _contract_mv) {
            if (_contract_mv == 0 || distance(contract_mv, _contract_mv) * 100 > _contract_mv * SMALL_CHANGE_PERCENT) {
                _nearby = startsNearby(contract_mv);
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
            if (_max_mv - _min_mv <= allowedSpread(contract_mv)) {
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

    /// How long @p contract_mv has been the active contract, 0 when update() has not seen it yet.
    uint32_t msAtContract(uint32_t now_ms, uint32_t contract_mv) const {
        return contract_mv != 0 && contract_mv == _contract_mv ? now_ms - _changed_ms : 0;
    }

private:
    static uint32_t distance(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }
    static bool inBand(uint32_t contract_mv, uint32_t vbus_mv) {
        return distance(contract_mv, vbus_mv) * 100 <= contract_mv * BAND_PERCENT;
    }

    static uint32_t allowedSpread(uint32_t mv) {
        const uint32_t spread_mv = mv * STABLE_SPREAD_PERMILLE / 1000;
        return spread_mv < STABLE_SPREAD_MIN_MV ? STABLE_SPREAD_MIN_MV : spread_mv;
    }

    // Last voltage VBUS has rested at, whatever the contract says.
    void trackRest(uint32_t now_ms, uint32_t vbus_mv) {
        if (_anchor_mv == 0 || distance(vbus_mv, _anchor_mv) > allowedSpread(_anchor_mv)) {
            _anchor_mv = vbus_mv;
            _anchor_ms = now_ms;
            _at_rest = false;
        } else if (now_ms - _anchor_ms >= REST_MS) {
            _rest_mv = _anchor_mv;
            _at_rest = true;
        }
    }

    // A request is over once its contract has been seen and replaced (CC regulation, charger).
    void trackRequest(uint32_t contract_mv) {
        if (_request_mv == 0) {
            return;
        }
        if (distance(contract_mv, _request_mv) * 100 <= _request_mv * SMALL_CHANGE_PERCENT) {
            _answered = true;
        } else if (_answered) {
            _request_mv = 0;
        }
    }

    static bool isNearby(uint32_t contract_mv, uint32_t from_mv) {
        return distance(contract_mv, from_mv) * 100 <= contract_mv * NEARBY_PERCENT;
    }

    // Could the voltage before this contract pass for the new one? The previous contract is
    // exact, but it can be outdated: then the measured voltage tells where VBUS starts from.
    bool startsNearby(uint32_t contract_mv) const {
        const uint32_t from_mv = _contract_mv != 0 ? _contract_mv : DEFAULT_VBUS_MV;
        if (contract_mv == from_mv && (_rest_mv == 0 || inBand(from_mv, _rest_mv))) {
            return false;  // Nothing moves
        }
        if (_request_mv != 0 && _answered && _before_request_mv != 0) {
            return isNearby(contract_mv, _before_request_mv);
        }
        if (_rest_mv != 0 && !inBand(from_mv, _rest_mv)) {
            return isNearby(contract_mv, _rest_mv);
        }
        return contract_mv != from_mv && isNearby(contract_mv, from_mv);
    }

    bool _started = false;
    bool _steady = false;
    bool _at_rest = false;       // VBUS is at _rest_mv now
    bool _nearby = false;        // The previous voltage was close to the current contract
    uint32_t _contract_mv = 0;   // 0: none
    uint32_t _anchor_mv = 0;
    uint32_t _anchor_ms = 0;
    uint32_t _rest_mv = 0;
    uint32_t _request_mv = 0;         // 0: nothing requested yet
    uint32_t _before_request_mv = 0;  // VBUS at rest before that request, 0 when unknown
    bool _answered = false;           // The requested contract has been seen
    uint32_t _changed_ms = 0;
    uint32_t _steady_ms = 0;
    uint32_t _min_mv = 0;
    uint32_t _max_mv = 0;
};

#endif // VOLTAGE_SETTLING_H
