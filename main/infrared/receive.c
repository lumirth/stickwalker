#include "receive.h"
#include "bus_phase.h"
#include "esp_cpu.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "hal/dedic_gpio_cpu_ll.h"
#include <string.h>

#include "driver/dedic_gpio.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "soc/gpio_reg.h"
#include "soc/io_mux_reg.h"
#include <stddef.h>

#ifndef CONFIG_FREERTOS_UNICORE
#error                                                                                             \
    "Build Connect with CONFIG_FREERTOS_UNICORE=y. Fresh builds use sdkconfig.defaults. Remove build/firmware/sdkconfig after a configuration change."
#endif

typedef struct {
    uint32_t gpio, mux;
    uint32_t start, middle, finish;
    uint32_t before, during, after;
    uint32_t wait, gap, spread;
    uint16_t *ring;
    uint32_t origin, first, post, count;
    uint32_t min_after, max_after, early_mask;
    int32_t direction;
    uint32_t epoch, rotation;
} Gates;
_Static_assert(offsetof(Gates, first) == 52 && offsetof(Gates, epoch) == 80 &&
                   sizeof(Gates) == 88 && IR_RING == 16384,
               "Update measure.S alongside the gate layout");
extern unsigned ir_measure(Gates *settings);
extern unsigned ir_measure2(Gates *settings);
extern unsigned ir_measure3(Gates *settings);
extern unsigned ir_measure5(Gates *settings);

static unsigned measure(Gates *g, Exposure e)
{
    if (e.stride == 5) return ir_measure5(g);
    if (e.stride == 3) return ir_measure3(g);
    if (e.stride == 2) return ir_measure2(g);
    return ir_measure(g);
}

// Select GPIO, input enabled and drive strength zero (about 5 mA).
enum { G5 = 1 << 5, PIN = (FUNC_GPIO5_GPIO5 << MCU_SEL_S) | FUN_IE };
static uint16_t records[IR_RING];
static dedic_gpio_bundle_handle_t input;
static Receiver radio;
static uint32_t epoch;
static uint32_t rotation;

static IRAM_ATTR __attribute__((noinline)) void align_clock(void)
{
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    uint32_t start, stop;
    asm volatile ("rsr.ccount %0\n"
                  "loop %2, 1f\n"
                  "nop.n\n"
                  "1: rsr.ccount %1\n"
                  : "=&a"(start), "=a"(stop) : "a"(IR_NOP_TEST) : "memory");
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    epoch = stop;
    rotation = ir_rotation(stop - start);
}

static Gates instructions(Exposure e)
{
    const unsigned loads[] = {PIN, PIN | FUN_PD, PIN | FUN_PU};
    epoch = ir_epoch(epoch, esp_cpu_get_cycle_count());
    return (Gates){
        .epoch = epoch,
        .rotation = rotation,
        .gpio = DR_REG_GPIO_BASE,
        .mux = IO_MUX_GPIO5_REG,
        .start = loads[e.start],
        .middle = loads[e.middle],
        .finish = loads[e.finish],
        .before = e.before,
        .during = e.during,
        .after = e.after,
        .min_after = e.after,
        .max_after = e.after,
        .early_mask = IR_EARLY,
        .direction = ir_direction(e),
        .ring = records,
        .first = INT32_MAX,
        .post = IR_RING - IR_HEAD,
        .gap = IR_GAP,
        .wait = UINT32_MAX,
        .spread = IR_READS,
        .count = IR_CAL,
    };
}

static void probe(void *ctx, Exposure e, uint16_t words[IR_CAL])
{
    Gates g = instructions(e);
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    measure(&g, e);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    memcpy(words, records, IR_CAL * sizeof(*words));
    if (ctx) ir_report_probe(e, words);
}

// Bright light can overwhelm the pull-up. Try the same recharge as a
// normal listen, with two checks a few pulse widths apart. A persistently
// low pad (including a diode fitted backwards) should never enter the loop.
static IRAM_ATTR __attribute__((noinline)) bool charges(void)
{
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
    return (high & 1) != 0;
}

IrFault receiver_open(void)
{
    const int pin = GPIO_NUM_5;
    const dedic_gpio_bundle_config_t cfg = {.gpio_array = &pin, .array_size = 1, .flags.in_en = 1};
    uint32_t mask;
    if (gpio_reset_pin(pin) != ESP_OK || gpio_set_direction(pin, GPIO_MODE_INPUT) != ESP_OK ||
        dedic_gpio_new_bundle(&cfg, &input) != ESP_OK ||
        dedic_gpio_get_in_mask(input, &mask) != ESP_OK || mask != 1) {
        return IR_INPUT;
    }
    REG_WRITE(GPIO_PIN5_REG, 0); // bypass both synchronizers, push-pull on drive
    if (!charges()) return IR_CLAMPED;
    align_clock();
    if (!ir_aim(&radio, probe, &radio)) return IR_AIM;
    ir_report_aim(&radio);
    return IR_READY;
}

IrCheck receiver_prepare(void)
{
    // A final receipt can follow the last listen. Its calibration uses
    // slots 0..9 and the dummy predecessor. Keep that decision replayable.
    uint16_t first[IR_CAL], predecessor = records[IR_RING - 1];
    memcpy(first, records, sizeof(first));
    IrCheck check = ir_refresh(&radio, probe, NULL);
    memcpy(records, first, sizeof(first));
    records[IR_RING - 1] = predecessor;
    return check;
}

void receiver_close(void)
{
    if (input) {
        dedic_gpio_del_bundle(input);
        input = NULL;
    }
    gpio_reset_pin(GPIO_NUM_5);
    gpio_pullup_dis(GPIO_NUM_5);
}

int receiver_read(uint8_t *wire, unsigned timeout_us)
{
    Gates g = instructions(radio.gate);
    g.count = UINT32_MAX;
    g.wait = timeout_us * 240;
    g.spread = IR_TRIGGER - 1;
    g.min_after = g.after > IR_ADVANCE ? g.after - IR_ADVANCE : 1;
    g.max_after = g.after + IR_RETARD;
    int64_t start = esp_timer_get_time();
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    unsigned end = measure(&g, radio.gate);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    int64_t stop = esp_timer_get_time();
    int n = ir_decode(&radio, records, g.first, end, wire);
    ir_report_listen(start, stop, wire, n, &radio, g.after, g.first, end, records);
    return n;
}
