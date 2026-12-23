#pragma once

#include <cstdint>

// ============================================================================
// Hardware trace (diagnostic builds only: cmake -DPD240W_TRACE=ON)
// ============================================================================
// Streams timestamped I2C transactions, VBUS samples and input edges to a computer
// through the SWD debug probe (RTT), together with the console. USB-C stays free for the
// charger. Record it with tools/trace_capture.py.
//
// Record: 0xA5, type, payload length, time [us, u32], payload. All little-endian.
//   'I' I2C : address, flags (bit 0 read), result (i16), duration [us, u16],
//             repeats skipped (u8), register, length (u16), data (64 bytes at most)
//   'V' VBUS: ADC average of 4 samples (u16)
//   'P' pins: GPIO levels (u32)
//   'D' lost: records dropped since the last one (u16)
// ============================================================================

namespace Trace {

void init();    // Call right after stdio_init_all()
void update();  // Call from the main loop

}  // namespace Trace
