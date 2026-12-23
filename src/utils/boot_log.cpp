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

constexpr uint32_t RECORD_MS = 30000;
constexpr uint32_t FLUSH_INTERVAL_MS = 50;
constexpr uint32_t MAX_PAGES_PER_FLUSH = 4;

constexpr uint32_t MAGIC = 0x32474C42;  // "BLG2"
constexpr uint32_t SLOT_COUNT = 8;
constexpr uint32_t SLOT_SIZE = 2 * FLASH_SECTOR_SIZE;
// Below the settings sector and the restore guard sector.
constexpr uint32_t LOG_OFFSET = PICO_FLASH_SIZE_BYTES - 2 * FLASH_SECTOR_SIZE - SLOT_COUNT * SLOT_SIZE;

// The text ends at the first blank (0xFF) byte: a power cut needs no closing write.
struct Slot {
    uint32_t magic;
    uint32_t sequence;
    char text[SLOT_SIZE - 2 * sizeof(uint32_t)];
};
static_assert(sizeof(Slot) == SLOT_SIZE, "a slot must fill whole flash sectors");

Slot s_log;
uint32_t s_length = 0;   // Text bytes recorded in RAM
uint32_t s_flushed = 0;  // Slot bytes already in flash
uint32_t s_offset = 0;   // Flash offset of this boot's slot
absolute_time_t s_next_flush = nil_time;
bool s_recording = false;
bool s_paused = false;
bool s_line_start = true;

void append(const char* text, uint32_t length) {
    if (length > sizeof(s_log.text) - s_length) {
        length = sizeof(s_log.text) - s_length;
    }
    memcpy(s_log.text + s_length, text, length);
    s_length += length;
}

void capture(const char* text, int length) {
    if (!s_recording || s_paused) return;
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

uint32_t newestSequence() {
    uint32_t newest = 0;
    for (uint32_t i = 0; i < SLOT_COUNT; i++) {
        if (slotAt(i)->magic == MAGIC && slotAt(i)->sequence > newest) newest = slotAt(i)->sequence;
    }
    return newest;
}

}  // namespace

namespace BootLog {

void init() {
    memset(&s_log, 0xFF, sizeof(s_log));
    s_log.magic = MAGIC;
    s_log.sequence = newestSequence() + 1;
    s_offset = LOG_OFFSET + (s_log.sequence % SLOT_COUNT) * SLOT_SIZE;

    // Erase now, before the watchdog is armed and long before the output can be on.
    for (uint32_t sector = 0; sector < SLOT_SIZE; sector += FLASH_SECTOR_SIZE) {
        uint32_t interrupts = save_and_disable_interrupts();
        flash_range_erase(s_offset + sector, FLASH_SECTOR_SIZE);
        restore_interrupts(interrupts);
    }

    s_recording = true;
    s_driver.out_chars = capture;
    stdio_set_driver_enabled(&s_driver, true);
}

void update() {
    // Programming holds off the overcurrent interrupt for a few ms: only with the output off.
    if (!s_recording || hw.loadSwitch.read() ||
        absolute_time_diff_us(s_next_flush, get_absolute_time()) < 0) {
        return;
    }
    s_next_flush = make_timeout_time_ms(FLUSH_INTERVAL_MS);

    const uint32_t end = offsetof(Slot, text) + s_length;
    for (uint32_t page = 0; page < MAX_PAGES_PER_FLUSH && s_flushed < end; page++) {
        // A page may be programmed again with more text: the bytes already there are the
        // same, and the ones after the text are blank.
        const uint32_t start = s_flushed / FLASH_PAGE_SIZE * FLASH_PAGE_SIZE;
        uint32_t interrupts = save_and_disable_interrupts();
        flash_range_program(s_offset + start, reinterpret_cast<const uint8_t*>(&s_log) + start, FLASH_PAGE_SIZE);
        restore_interrupts(interrupts);
        s_flushed = start + FLASH_PAGE_SIZE < end ? start + FLASH_PAGE_SIZE : end;
    }

    if (s_flushed == end && to_ms_since_boot(get_absolute_time()) >= RECORD_MS) {
        s_recording = false;
        stdio_set_driver_enabled(&s_driver, false);
    }
}

void dump() {
    s_paused = true;  // Do not record the dump itself
    const uint32_t newest = newestSequence();
    for (uint32_t back = SLOT_COUNT; back-- > 0;) {
        if (newest <= back) continue;
        const uint32_t sequence = newest - back;
        const Slot* slot = slotAt(sequence % SLOT_COUNT);
        if (slot->magic != MAGIC || slot->sequence != sequence) continue;
        printf("===== BOOT %lu =====\n", sequence);
        const char* end = static_cast<const char*>(memchr(slot->text, 0xFF, sizeof(slot->text)));
        const uint32_t length = end ? end - slot->text : sizeof(slot->text);
        for (uint32_t i = 0; i < length; i += 64) {
            watchdog_update();
            const uint32_t left = length - i;
            printf("%.*s", static_cast<int>(left < 64 ? left : 64), slot->text + i);
        }
        printf("\n");
    }
    printf("===== END =====\n");
    s_paused = false;
}

}  // namespace BootLog

#endif  // PD240W_BOOT_LOG
