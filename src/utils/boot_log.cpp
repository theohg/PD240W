#include "utils/boot_log.h"

#if PD240W_BOOT_LOG

#include <cstdio>
#include <cstring>

#include "hardware.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/stdio.h"
#include "pico/stdio/driver.h"
#include "pico/stdlib.h"

namespace {

// Longer than the startup restore can take (12 s after the boot screen).
constexpr uint32_t SAVE_AFTER_MS = 18000;

constexpr uint32_t MAGIC = 0x474F4C42;  // "BLOG"
constexpr uint32_t SLOT_COUNT = 8;
constexpr uint32_t SLOT_SIZE = 2 * FLASH_SECTOR_SIZE;
// Below the settings sector and the restore guard sector.
constexpr uint32_t LOG_OFFSET = PICO_FLASH_SIZE_BYTES - 2 * FLASH_SECTOR_SIZE - SLOT_COUNT * SLOT_SIZE;

struct Slot {
    uint32_t magic;
    uint32_t sequence;
    uint32_t length;
    char text[SLOT_SIZE - 3 * sizeof(uint32_t)];
};
static_assert(sizeof(Slot) == SLOT_SIZE, "a slot must fill whole flash sectors");

Slot s_log;
bool s_recording = false;
bool s_line_start = true;

void append(const char* text, uint32_t length) {
    if (length > sizeof(s_log.text) - s_log.length) {
        length = sizeof(s_log.text) - s_log.length;
    }
    memcpy(s_log.text + s_log.length, text, length);
    s_log.length += length;
}

void capture(const char* text, int length) {
    if (!s_recording) return;
    for (int i = 0; i < length; i++) {
        if (s_line_start) {
            char stamp[16];
            int n = snprintf(stamp, sizeof(stamp), "%6lu ", to_ms_since_boot(get_absolute_time()));
            append(stamp, n);
            s_line_start = false;
        }
        append(&text[i], 1);
        if (text[i] == '\n') s_line_start = true;
    }
}

stdio_driver_t s_driver = {};

const Slot* slotAt(uint32_t index) {
    return reinterpret_cast<const Slot*>(XIP_BASE + LOG_OFFSET + index * SLOT_SIZE);
}

bool isValid(const Slot* slot) {
    return slot->magic == MAGIC && slot->length <= sizeof(slot->text);
}

}  // namespace

namespace BootLog {

void init() {
    memset(&s_log, 0xFF, sizeof(s_log));
    s_log.length = 0;
    s_recording = true;
    s_driver.out_chars = capture;
    stdio_set_driver_enabled(&s_driver, true);
}

void update() {
    if (!s_recording || to_ms_since_boot(get_absolute_time()) < SAVE_AFTER_MS || hw.loadSwitch.read()) {
        return;  // Erasing blocks the overcurrent interrupt: only with the output off
    }
    s_recording = false;
    stdio_set_driver_enabled(&s_driver, false);

    uint32_t newest = 0;
    for (uint32_t i = 0; i < SLOT_COUNT; i++) {
        if (isValid(slotAt(i)) && slotAt(i)->sequence > newest) newest = slotAt(i)->sequence;
    }
    s_log.magic = MAGIC;
    s_log.sequence = newest + 1;
    const uint32_t offset = LOG_OFFSET + (s_log.sequence % SLOT_COUNT) * SLOT_SIZE;

    for (uint32_t sector = 0; sector < SLOT_SIZE; sector += FLASH_SECTOR_SIZE) {
        watchdog_update();
        uint32_t interrupts = save_and_disable_interrupts();
        flash_range_erase(offset + sector, FLASH_SECTOR_SIZE);
        flash_range_program(offset + sector, reinterpret_cast<const uint8_t*>(&s_log) + sector, FLASH_SECTOR_SIZE);
        restore_interrupts(interrupts);
    }
    printf("[INFO]  Boot log %lu saved\n", s_log.sequence);
}

void dump() {
    uint32_t newest = 0;
    for (uint32_t i = 0; i < SLOT_COUNT; i++) {
        if (isValid(slotAt(i)) && slotAt(i)->sequence > newest) newest = slotAt(i)->sequence;
    }
    for (uint32_t back = SLOT_COUNT; back-- > 0;) {
        if (newest <= back) continue;
        const uint32_t sequence = newest - back;
        const Slot* slot = slotAt(sequence % SLOT_COUNT);
        if (!isValid(slot) || slot->sequence != sequence) continue;
        printf("===== BOOT %lu =====\n", sequence);
        for (uint32_t i = 0; i < slot->length; i += 64) {
            watchdog_update();
            const uint32_t left = slot->length - i;
            printf("%.*s", static_cast<int>(left < 64 ? left : 64), slot->text + i);
        }
        printf("\n");
    }
    printf("===== END =====\n");
}

}  // namespace BootLog

#endif  // PD240W_BOOT_LOG
