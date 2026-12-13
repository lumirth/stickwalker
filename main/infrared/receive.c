#include "receive.h"
#include "radio.h"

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
} Gates;
_Static_assert(offsetof(Gates, first) == 52 && sizeof(Gates) == 80 && IR_RING == 16384,
               "Update measure.S alongside the gate layout");
extern unsigned ir_measure(Gates *settings);
extern unsigned ir_measure3(Gates *settings);
extern unsigned ir_measure5(Gates *settings);

static unsigned measure(Gates *g, Exposure e)
{
    if (e.stride == 5) return ir_measure5(g);
    if (e.stride == 3) return ir_measure3(g);
    return ir_measure(g);
}

static uint16_t records[IR_RING];
static dedic_gpio_bundle_handle_t input;
static Receiver radio;

static Gates instructions(Exposure e)
{
    const unsigned loads[] = {0x1200, 0x1200 | FUN_PD, 0x1200 | FUN_PU};
    return (Gates){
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
    (void)ctx;
    Gates g = instructions(e);
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    measure(&g, e);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    for (int i = 0; i < IR_CAL; ++i) words[i] = records[i];
}

bool receiver_open(void)
{
    const int pin = GPIO_NUM_5;
    const dedic_gpio_bundle_config_t cfg = {.gpio_array = &pin, .array_size = 1, .flags.in_en = 1};
    uint32_t mask;
    if (gpio_reset_pin(pin) != ESP_OK || gpio_set_direction(pin, GPIO_MODE_INPUT) != ESP_OK ||
        dedic_gpio_new_bundle(&cfg, &input) != ESP_OK ||
        dedic_gpio_get_in_mask(input, &mask) != ESP_OK || mask != 1)
        return false;
    REG_WRITE(GPIO_PIN5_REG, 0); // bypass both synchronizers, push-pull on drive
    return ir_aim(&radio, probe, NULL);
}

void receiver_prepare(void) { ir_refresh(&radio, probe, NULL); }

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
    unsigned level = portSET_INTERRUPT_MASK_FROM_ISR();
    unsigned end = measure(&g, radio.gate);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(level);
    return ir_decode(&radio, records, g.first, end, wire);
}
