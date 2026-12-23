#pragma once

// ============================================================================
// Boot log (diagnostic builds only: cmake -DPD240W_BOOT_LOG=ON)
// ============================================================================
// The charger uses the same USB-C port as the USB console, so a boot on a charger
// cannot be watched live. This keeps a copy of the first console output in RAM and
// writes it to spare flash SAVE_AFTER_MS after boot. SYST:BOOTLOG? prints the last
// boots once the board is plugged into a computer.
// ============================================================================

namespace BootLog {

void init();    // Call right after stdio_init_all()
void update();  // Call from the main loop; saves once, while the output is off
void dump();    // Print the stored boots, oldest first

}  // namespace BootLog
