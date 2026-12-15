#include "receive.h"
#include "bus_phase.h"
#include "esp_cpu.h"
#include "esp_timer.h"
#include "diode.h"
#include <string.h>

#include "driver/dedic_gpio.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_rom_gpio.h"
#include "freertos/FreeRTOS.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_sig_map.h"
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
    uint32_t previous_dip;
} Gates;
_Static_assert(offsetof(Gates, first) == 52 && offsetof(Gates, epoch) == 80 &&
                   offsetof(Gates, previous_dip) == 88 && sizeof(Gates) == 92 && IR_RING == 16384,
               "Update measure.S alongside the gate layout");
_Static_assert(IR_DIP_MIN == 3072 / 3 && IR_DIP_MAX == (65535 + 3072) / 3,
               "Update the dip interval and unsigned range test in measure.S together");
extern unsigned ir_float(Gates *settings);
extern unsigned ir_measure(Gates *settings);
extern unsigned ir_measure2(Gates *settings);
extern unsigned ir_measure3(Gates *settings);
extern unsigned ir_measure5(Gates *settings);

static unsigned measure(Gates *g, Exposure e)
{
    if (!e.before) return ir_float(g);
    if (e.stride == 5) return ir_measure5(g);
    if (e.stride == 3) return ir_measure3(g);
    if (e.stride == 2) return ir_measure2(g);
    return ir_measure(g);
}

// Select GPIO, input enabled and drive strength zero (about 5 mA).
enum { PIN = (FUNC_GPIO5_GPIO5 << MCU_SEL_S) | FUN_IE };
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
        .previous_dip = -65536u,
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

IrFault receiver_open(void)
{
    // Reserve the whole low nibble on the foreground CPU. Feed only
    // G5 into the matrix, then ground the three spare inputs internally.
    // measure.S can sum eight words before masking. G4 and G6 stay free.
    const int pins[] = {GPIO_NUM_5, GPIO_NUM_5, GPIO_NUM_5, GPIO_NUM_5};
    const dedic_gpio_bundle_config_t cfg = {.gpio_array = pins, .array_size = 4, .flags.in_en = 1};
    uint32_t mask;
    if (gpio_reset_pin(GPIO_NUM_5) != ESP_OK || gpio_set_direction(GPIO_NUM_5, GPIO_MODE_INPUT) != ESP_OK ||
        dedic_gpio_new_bundle(&cfg, &input) != ESP_OK ||
        dedic_gpio_get_in_mask(input, &mask) != ESP_OK || mask != 15) {
        return IR_INPUT;
    }
    for (int i = PRO_ALONEGPIO_IN1_IDX; i <= PRO_ALONEGPIO_IN3_IDX; ++i)
        esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ZERO_INPUT, i, false);
    REG_WRITE(GPIO_PIN5_REG, 0); // bypass both synchronizers, push-pull on drive
    if (!diode_charges(1)) return IR_CLAMPED;
    align_clock();
    if (!ir_aim(&radio, IR_DISCOVERY, probe, &radio)) return IR_AIM;
    ir_report_aim(&radio);
    return IR_READY;
}

IrCheck receiver_prepare(IrDuty duty)
{
    // A final receipt can follow the last listen. Its calibration uses
    // slots 0..9 and the dummy predecessor. Keep that decision replayable.
    uint16_t first[IR_CAL], predecessor = records[IR_RING - 1];
    memcpy(first, records, sizeof(first));
    IrCheck check = ir_refresh(&radio, duty, probe, NULL);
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
    g.min_after = radio.min_after;
    g.max_after = radio.max_after;
    int64_t start = esp_timer_get_time();
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    unsigned end = measure(&g, radio.gate);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    int64_t stop = esp_timer_get_time();
    int n = ir_decode(&radio, records, g.first, end, wire);
    ir_report_listen(start, stop, wire, n, &radio, g.after, g.first, end, records);
    return n;
}
