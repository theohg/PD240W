#include "utils/trace.h"

#if PD240W_TRACE

#include <cstring>

#include "SEGGER_RTT.h"
#include "config/board_config.h"
#include "hardware/adc.h"
#include "hardware/i2c.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "pico/multicore.h"
#include "pico/time.h"

namespace {

constexpr unsigned CHANNEL = 1;  // Channel 0 is the console
constexpr uint32_t BUFFER_SIZE = 32768;
constexpr uint8_t SYNC = 0xA5;
constexpr uint8_t MAX_DATA = 64;
constexpr uint32_t VBUS_PERIOD_US = 10000;
// An unchanged answer is only recorded again after this time.
constexpr uint32_t REPEAT_US = 1000000;
// The INA228 measures all the time: one record per register is enough for a trend.
constexpr uint32_t INA_PERIOD_US = 100000;
constexpr uint32_t SLOW_US = 3000;

constexpr uint32_t PIN_MASK = 1u << Board::PIN_BTN_1 | 1u << Board::PIN_BTN_2 | 1u << Board::PIN_ENC_A |
                              1u << Board::PIN_ENC_B | 1u << Board::PIN_ENC_BTN | 1u << Board::PIN_USB_PD_IRQ |
                              1u << Board::PIN_SWITCH_EN | 1u << Board::PIN_SWITCH_EN_READ;

uint8_t s_buffer[BUFFER_SIZE];
volatile uint16_t s_dropped = 0;
bool s_ready = false;
repeating_timer_t s_timer;

struct __attribute__((packed)) Header {
    uint8_t sync;
    uint8_t type;
    uint8_t length;
    uint32_t time_us;
};

struct __attribute__((packed)) I2cRecord {
    uint8_t address;
    uint8_t flags;
    int16_t result;
    uint16_t duration_us;
    uint8_t skipped;
    uint8_t reg;
    uint16_t length;
    uint8_t data[MAX_DATA];
};

// Called from the main loop and from the timer interrupt.
void emit(char type, uint32_t time_us, const void* payload, uint8_t length) {
    struct __attribute__((packed)) {
        Header header;
        uint8_t payload[sizeof(I2cRecord)];
    } record;
    const uint32_t irq = save_and_disable_interrupts();
    if (s_dropped != 0) {
        const uint16_t dropped = s_dropped;
        record.header = {SYNC, 'D', sizeof(dropped), time_us};
        memcpy(record.payload, &dropped, sizeof(dropped));
        if (SEGGER_RTT_Write(CHANNEL, &record, sizeof(Header) + sizeof(dropped)) != 0) {
            s_dropped = 0;
        }
    }
    record.header = {SYNC, static_cast<uint8_t>(type), length, time_us};
    memcpy(record.payload, payload, length);
    if (SEGGER_RTT_Write(CHANNEL, &record, sizeof(Header) + length) == 0 && s_dropped != UINT16_MAX) {
        s_dropped = s_dropped + 1;
    }
    restore_interrupts(irq);
}

// ---------------------------------------------------------------------------
// VBUS: sampled from an interrupt, because drawing a screen blocks the main loop
// ---------------------------------------------------------------------------

bool sampleVbus(repeating_timer_t*) {
    if ((adc_hw->cs & (ADC_CS_EN_BITS | ADC_CS_READY_BITS)) != (ADC_CS_EN_BITS | ADC_CS_READY_BITS)) {
        return true;  // The driver is initializing the ADC
    }
    const uint32_t now = time_us_32();
    const uint channel = adc_get_selected_input();
    adc_select_input(Board::ADC_CH_VOLTAGE);
    uint16_t sum = 0;
    for (int i = 0; i < 4; i++) sum += adc_read();
    // The main loop may be between its own conversion and reading the result: redo it.
    adc_select_input(channel);
    adc_read();
    sum /= 4;
    emit('V', now, &sum, sizeof(sum));
    return true;
}

// ---------------------------------------------------------------------------
// Pins: watched by core 1, fast enough to see contacts bounce
// ---------------------------------------------------------------------------
// Runs from RAM only: core 0 may be erasing the flash.

struct Edge {
    uint32_t time_us;
    uint32_t levels;
};
constexpr uint32_t EDGE_COUNT = 512;  // Power of two
Edge s_edges[EDGE_COUNT];
volatile uint32_t s_edge_head = 0;
volatile uint32_t s_edge_tail = 0;
uint32_t s_core1_stack[256];

void __no_inline_not_in_flash_func(watchPins)() {
    save_and_disable_interrupts();
    uint32_t last = ~0u;
    while (true) {
        const uint32_t levels = sio_hw->gpio_in & PIN_MASK;
        if (levels == last) continue;
        const uint32_t head = s_edge_head;
        if (head - s_edge_tail >= EDGE_COUNT) continue;  // Full: keep the final level for later
        s_edges[head % EDGE_COUNT] = {timer_hw->timerawl, levels};
        __dmb();
        s_edge_head = head + 1;
        last = levels;
    }
}

// ---------------------------------------------------------------------------
// I2C
// ---------------------------------------------------------------------------

struct LastRead {
    uint8_t address;
    uint8_t reg;
    uint8_t skipped;
    uint32_t hash;
    uint32_t time_us;
};
LastRead s_last[48];
uint32_t s_last_count = 0;
uint8_t s_pointer = 0;        // Register selected by the last write without a stop
uint32_t s_pointer_time = 0;
bool s_pointer_set = false;

// @return true when this answer adds nothing. Otherwise sets the number of skipped ones.
bool isRepeat(uint8_t address, uint8_t reg, const uint8_t* data, size_t length, uint32_t now, uint8_t& skipped) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; i++) hash = (hash ^ data[i]) * 16777619u;
    for (uint32_t i = 0; i < s_last_count; i++) {
        LastRead& last = s_last[i];
        if (last.address != address || last.reg != reg) continue;
        const uint32_t age = now - last.time_us;
        const bool repeat = address == Board::I2C_ADDR_INA228 ? age < INA_PERIOD_US
                                                              : last.hash == hash && age < REPEAT_US;
        if (repeat && last.skipped != UINT8_MAX) {
            last.skipped++;
            return true;
        }
        skipped = last.skipped;
        last = {address, reg, 0, hash, now};
        return false;
    }
    if (s_last_count < count_of(s_last)) s_last[s_last_count++] = {address, reg, 0, hash, now};
    return false;
}

void record(uint8_t address, bool read, int result, uint32_t start, uint8_t reg, const uint8_t* data, size_t length) {
    if (!s_ready) return;
    const uint32_t duration = time_us_32() - start;
    uint8_t skipped = 0;
    const bool ok = result == static_cast<int>(length);
    if (read && ok && duration < SLOW_US && isRepeat(address, reg, data, length, start, skipped)) return;
    I2cRecord r;
    r.address = address;
    r.flags = read ? 1 : 0;
    r.result = static_cast<int16_t>(result);
    r.duration_us = duration > UINT16_MAX ? UINT16_MAX : static_cast<uint16_t>(duration);
    r.skipped = skipped;
    r.reg = reg;
    r.length = static_cast<uint16_t>(length);
    const size_t stored = length > MAX_DATA ? MAX_DATA : length;
    memcpy(r.data, data, stored);
    emit('I', start, &r, static_cast<uint8_t>(sizeof(r) - MAX_DATA + stored));
}

void recordWrite(uint8_t address, const uint8_t* src, size_t length, bool nostop, int result, uint32_t start) {
    if (nostop && length == 1 && result == 1) {
        s_pointer = src[0];  // Recorded with the read that follows
        s_pointer_time = start;
        s_pointer_set = true;
        return;
    }
    s_pointer_set = false;
    record(address, false, result, start, length > 0 ? src[0] : 0, src, length);
}

void recordRead(uint8_t address, const uint8_t* dst, size_t length, int result, uint32_t start) {
    record(address, true, result, s_pointer_set ? s_pointer_time : start, s_pointer_set ? s_pointer : 0xFF, dst, length);
    s_pointer_set = false;
}

}  // namespace

// The linker sends every SDK I2C call here (--wrap in CMakeLists.txt).
extern "C" {
int __real_i2c_write_blocking_until(i2c_inst_t*, uint8_t, const uint8_t*, size_t, bool, absolute_time_t);
int __real_i2c_read_blocking_until(i2c_inst_t*, uint8_t, uint8_t*, size_t, bool, absolute_time_t);
int __real_i2c_write_blocking(i2c_inst_t*, uint8_t, const uint8_t*, size_t, bool);

int __wrap_i2c_write_blocking_until(i2c_inst_t* i2c, uint8_t addr, const uint8_t* src, size_t len, bool nostop,
                                    absolute_time_t until) {
    const uint32_t start = time_us_32();
    const int result = __real_i2c_write_blocking_until(i2c, addr, src, len, nostop, until);
    recordWrite(addr, src, len, nostop, result, start);
    return result;
}

int __wrap_i2c_read_blocking_until(i2c_inst_t* i2c, uint8_t addr, uint8_t* dst, size_t len, bool nostop,
                                   absolute_time_t until) {
    const uint32_t start = time_us_32();
    const int result = __real_i2c_read_blocking_until(i2c, addr, dst, len, nostop, until);
    recordRead(addr, dst, len, result, start);
    return result;
}

int __wrap_i2c_write_blocking(i2c_inst_t* i2c, uint8_t addr, const uint8_t* src, size_t len, bool nostop) {
    const uint32_t start = time_us_32();
    const int result = __real_i2c_write_blocking(i2c, addr, src, len, nostop);
    recordWrite(addr, src, len, nostop, result, start);
    return result;
}
}

namespace Trace {

void init() {
    SEGGER_RTT_ConfigUpBuffer(CHANNEL, "trace", s_buffer, sizeof(s_buffer), SEGGER_RTT_MODE_NO_BLOCK_SKIP);
    adc_init();
    adc_gpio_init(Board::PIN_ADC_VOLT);
    s_ready = true;
    // Negative: from start to start
    add_repeating_timer_us(-static_cast<int64_t>(VBUS_PERIOD_US), sampleVbus, nullptr, &s_timer);
    multicore_launch_core1_with_stack(watchPins, s_core1_stack, sizeof(s_core1_stack));
}

void update() {
    while (s_edge_tail != s_edge_head) {
        __dmb();
        const Edge edge = s_edges[s_edge_tail % EDGE_COUNT];
        s_edge_tail = s_edge_tail + 1;
        emit('P', edge.time_us, &edge.levels, sizeof(edge.levels));
    }
}

}  // namespace Trace

#endif  // PD240W_TRACE
