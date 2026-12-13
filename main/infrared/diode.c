#include "board.h"
#include "driver/dedic_gpio.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "hal/dedic_gpio_cpu_ll.h"
#include "report.h"
#include "soc/gpio_reg.h"
#include "soc/io_mux_reg.h"

enum { G5 = 1 << 5, PIN = (FUNC_GPIO5_GPIO5 << MCU_SEL_S) | FUN_IE };

// A bright background can overpower a pull-up. A forward-biased
// junction or a short holds low even during active recharge.
bool IRAM_ATTR diode_charges(unsigned mask) {
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    REG_WRITE(IO_MUX_GPIO5_REG, PIN);
    REG_WRITE(GPIO_OUT_W1TS_REG, G5);
    REG_WRITE(GPIO_ENABLE_W1TS_REG, G5);
    esp_rom_delay_us(1);
    unsigned high = dedic_gpio_cpu_ll_read_in();
    esp_rom_delay_us(4);
    high |= dedic_gpio_cpu_ll_read_in();
    REG_WRITE(GPIO_ENABLE_W1TC_REG, G5);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    return (high & mask) != 0;
}

// Integrate the old level for 64 equally spaced reads after reversing
// the pull. Price the loop with its own clock. The write and first-read
// delay is common to all three pads and drops out of the difference.
static IRAM_ATTR __attribute__((noinline)) unsigned crossing(uint32_t mux, unsigned pull,
                                                             unsigned bit) {
    unsigned sum = 0, high, first, last;
    asm volatile("s32i %7, %6, 0\n"
                 "memw\n"
                 "rsr.ccount %0\n"
                 "loop %5, 1f\n"
                 "ee.get_gpio_in %2\n"
                 "and %2, %2, %4\n"
                 "add.n %3, %3, %2\n"
                 "1: rsr.ccount %1\n"
                 : "=&a"(first), "=a"(last), "=&a"(high), "+&a"(sum)
                 : "a"(1u << bit), "a"(64), "a"(mux), "a"(PIN | pull)
                 : "memory");
    unsigned old = pull == FUN_PD ? sum >> bit : 64 - (sum >> bit);
    return (old * (last - first) + 32) / 64;
}

static IRAM_ATTR Swing swing_time(uint32_t mux, unsigned bit) {
    REG_WRITE(mux, PIN | FUN_PU);
    esp_rom_delay_us(4);
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    unsigned fall = crossing(mux, FUN_PD, bit);
    esp_rom_delay_us(4);
    unsigned rise = crossing(mux, FUN_PU, bit);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    return (Swing){fall, rise};
}

// Run immediately after the rising swing. Photocurrent can both
// shorten the fall and delay the rise. In that light let the diode
// identify itself by discharging the floating pad. Even 50 nA of
// leakage takes at least 30 µs to remove 0.75 V from 2 pF.
static IRAM_ATTR DiodeBias bias(void) {
    esp_rom_delay_us(4);
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    bool high = dedic_gpio_cpu_ll_read_in() & 2;
    REG_WRITE(IO_MUX_GPIO5_REG, PIN);
    esp_rom_delay_us(12);
    bool held = dedic_gpio_cpu_ll_read_in() & 2;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    if (high)
        return held ? DIODE_HELD : DIODE_DISCHARGED;
    return diode_charges(2) ? DIODE_ACTIVE : DIODE_CLAMPED;
}

Diode diode_check(uint64_t now) {
    // Temporary, input-only bundle. Never drive the neighboring contacts.
    const int pins[] = {4, 5, 6};
    const dedic_gpio_bundle_config_t config = {
        .gpio_array = pins, .array_size = 3, .flags.in_en = 1};
    dedic_gpio_bundle_handle_t bundle = NULL;
    DiodeReading r = {0};
    if (!board_link_clock(true))
        return DIODE_OFF;
    const uint32_t old[] = {REG_READ(IO_MUX_GPIO4_REG), REG_READ(IO_MUX_GPIO5_REG),
                            REG_READ(IO_MUX_GPIO6_REG)};
    uint32_t mask;
    if (dedic_gpio_new_bundle(&config, &bundle) == ESP_OK &&
        dedic_gpio_get_in_mask(bundle, &mask) == ESP_OK && mask == 7) {
        r.g4 = swing_time(IO_MUX_GPIO4_REG, 0);
        r.g6 = swing_time(IO_MUX_GPIO6_REG, 2);
        r.g5 = swing_time(IO_MUX_GPIO5_REG, 1);
        r.bias = bias();
        r.state = diode_state(&r);
    }
    if (bundle)
        dedic_gpio_del_bundle(bundle);
    REG_WRITE(IO_MUX_GPIO4_REG, old[0]);
    REG_WRITE(IO_MUX_GPIO5_REG, old[1]);
    REG_WRITE(IO_MUX_GPIO6_REG, old[2]);
    board_link_clock(false);
    ir_report_diode(now, r);
    return r.state;
}
