# Changelog

## [2.0.5] - 2026-12-23

### Bug Fixes

- A saved 28/36/48 V fixed contract no longer sends the board into an endless reboot loop with chargers that reject a direct jump from 5 V. The firmware now waits at 5 V for the charger's profiles, then climbs in steps (5 V, 20 V, 28 V, target). Selecting these voltages from the menu or the CLI uses the same steps.
- Restoring the saved contract no longer gives up when the charger answers late or misses a request: the firmware retries for up to 12 s, in the background if needed, and tries again when the charger publishes more profiles. If three restores in a row cut the power before the voltage is reached, the next boot stays at 5 V, and the one after tries again. Unplugging the charger once the voltage is reached hardly counts.
- The board no longer reboots in a loop at the end of the boot bar. The PD controller can take 10 ms to answer while a charger attaches, but reads were abandoned after 5 ms (since v2.0.4). The next reads then returned corrupted charger profiles, and the firmware could request a voltage no charger offers. Reads now wait long enough, corrupted answers are rejected, and a fixed voltage above 20 V is never requested directly from 5 V.
- Auto-output now waits until the measured voltage has settled at the startup contract, so the load does not see the charger moving from another voltage. It waits about 1 s longer after restoring more than 20 V, and in highest-voltage mode, where the charger can still change or cut the voltage. In that mode a charger that only offers 5 V gets 5 s to offer more, then the output stays at 5 V.
- Selecting several voltages in quick succession no longer risks a direct jump into or out of the voltages above 20 V, which makes chargers cut the power. The firmware now also considers the measured voltage and unanswered requests, because some chargers report a new contract late.
- A voltage selected while the board is leaving a voltage above 20 V is no longer dropped in favor of the previous choice.
- The output can no longer be switched on during boot or while the voltage is climbing to a 28/36/48 V target, and auto-output waits for the saved voltage to be reached. If the output is switched on before the charger has answered, the voltage stays at 5 V.
- Auto-dim and the 20 s menu timeout now work. Before, neither fired until the Flash EEPROM screen had been opened once. Output buttons count as activity too.
- Accumulated charge (screen and `MEAS:CHARGE?`) no longer reads 1000x too high.
- Chargers offering PPS up to 21 V are no longer mistaken for EPR chargers, which hid their 28 V and higher profiles.
- Boot is up to 0.8 s faster when the charger's profiles are already known.
- Restoring a 28/36/48 V contract at boot is faster: each step follows the measured voltage instead of a fixed wait. The loading bar follows the real progress and is only full when the board is ready.
- Auto-output at boot now refuses to enable the output when the INA228 power monitor is missing, like the button and the CLI.
- An encoder press is no longer occasionally counted as two clicks.
- Entering remote mode with a menu open now returns to the main screen, so the RMT badge is visible.
- Fixed clipped temperature labels, the disconnect fault title, long charger names, and unreadable green text on the highlighted voltage.

### CLI

- Added `SYST:RESET?` (why the board last booted) and `SYST:FAULT:ACK` (clear a fault remotely).
- `OUTP:SW ON` answers `ERR VOLTAGE_CHANGING` during boot and during a climb to an EPR voltage.
- `MEAS:ALL?` now also returns `vbus_mv` and `charge_mah`, appended at the end.
- Log lines no longer contain color codes by default.

### Internal

- The firmware version is defined once, in `src/config/version.h`. UART and USB consoles are CMake options.
- Added the `PD240W_BOOT_LOG` build option, which stores the console output of the last boots in flash for `SYST:BOOTLOG?`. Diagnostic builds only.
- Added the `PD240W_TRACE` build option and `tools/trace_capture.py`, which record I2C traffic, VBUS and inputs through a debug probe. Diagnostic builds only.
- Release builds use the strict CI flags and check that the tag, version and changelog match.

## [2.0.4] - 2026-07-07

### Bug Fixes

- Waking the screen from auto-dim now restores the saved brightness instead of a stale menu value, and the encoder turn or button press that wakes the screen no longer also changes a menu selection or toggles the output.
- A fault that changes type while already faulted (e.g. overcurrent then overtemperature) now redraws the screen instead of leaving the previous fault's details on display.
- INA228 die-temperature readings are sign-corrected, fixing a spurious over-temperature fault when the board is cold.
- Thermal status no longer sticks at FAULT after cooling back into an already-latched warning band.
- A TPS26750 EEPROM flash can no longer be abandoned mid-write by a fault or menu timeout, preventing a half-programmed EEPROM.
- The load switch now refuses to enable when the INA228 power monitor failed to initialize, instead of silently enabling an unmonitored output with no overcurrent protection.
- Buzzer pitch is now correct below ~120 Hz, and the alarm tone can no longer latch on indefinitely.
- Added I2C timeouts and a watchdog to prevent bus-hang lockups; PPS/AVS keep-alive now backs off after a failed request instead of hammering the bus every loop.
- Fixed assorted display and LED glitches: LED stuck yellow after a fault clears, mis-clamped minimum brightness, and unreachable PDO-list rows after a mid-selection contract refresh.

### CLI

- `MEAS:ENERGY?` now reports energy in mWh; added `MEAS:CHARGE?` for delivered charge in mAh.
- About-screen firmware version strings now show clean release tags.

### Internal

- Major testability refactor: extracted the pure logic (PD diagnostics, PPS/AVS tuning, constant-current regulation, settings flash codec, thermal FSM, EPR safe-exit sequencing) into host-testable headers with a Snitch/ASan/UBSan unit-test suite, CI, and a 90% coverage floor.
- CI now builds our sources with `-Werror` so warning regressions fail the PR; deduplicated PPS/AVS keep-alive and PDO handling.

## [2.0.3] - 2026-07-04

### Features

- PPS voltage range now goes as low as 3.3V, matching the full USB-PD PPS spec.

### Improvements

- TPS26750 PD configuration is now pushed over I2C at boot instead of requiring an EEPROM flash, and flash size is configurable instead of hardcoded to 2MB.
- Bumped the shared TPS26750 driver, fixing Max Power showing 0W for non-PD chargers and other small bugs (brightness CLI, buzzer melody latch).
- Lowered the PD disconnect VBUS threshold to 3.3V.

### Internal

- Code-review cleanup pass (warnings, dead code, deduplication) and SDK bump to 2.3.0.

## [2.0.2] - 2026-06-25

### Internal

- Migrated the TPS26750 USB-PD driver to the shared `tps26750_multiplatform` submodule, replacing the in-tree driver.

### UI Improvements

- Added a TPS firmware version line to the About PD240W screen and tightened its spacing so the layout sits clear of the bottom navigation hint.

## [2.0.1] - 2026-06-16

### UI Improvements

- Voltage select menu now fits up to 10 contracts on screen (was 8) and sits closer to the header, reducing scrolling on chargers with many contracts.

## [2.0.0] - 2026-05-31

### USB-PD 3.1 / 3.2 Release

- Added USB-PD 3.1 and 3.2 firmware support, making AVS and EPR negotiation possible.
- Added completed constant-current control work, including an OFF current-limit mode and updated INA228 integration.
- Improved USB-PD behavior across Fixed, PPS, and EPR AVS profiles with closed-loop tuning, safer contract transitions, smarter startup restore, and better high-voltage charger handling.
- Added charger diagnostics and a USB serial CLI for remote inspection and control.
- Refreshed the interface with PD240W branding, smoother visuals, clearer about screens, richer boot information, and more configurable settings such as auto-dim control.
- Fixed reboot voltage spikes, badge and cursor restore issues, noisy logs, menu navigation edge cases, charger-change restore problems, and several AVS/EPR negotiation regressions.

## [1.0.0]

- Initial public firmware release.