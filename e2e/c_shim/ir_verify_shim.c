#include "infrared.h"
#include "infrared_decoder.h"
#include "infrared_calibration.h"
#include "diode.h"

#include <stdlib.h>
#include <string.h>

#ifndef CALIBRATION_SAMPLES
#define CALIBRATION_SAMPLES 4096u
#endif

#ifndef CALIBRATION_TIMEOUT_US
#define CALIBRATION_TIMEOUT_US 45000u
#endif

#ifndef RECHARGE_UNFENCED
#define RECHARGE_UNFENCED 0
#endif

#ifndef DIODE_DRIVE_CAP
#define DIODE_DRIVE_CAP 0u
#endif

#ifndef DIODE_DRIVE_MV
#define DIODE_DRIVE_MV 1150u
#endif

typedef struct InfraredDecoder IrDecoderOpaque;

InfraredDecoder *ir_dec_new(void)
{
    InfraredDecoder *d = (InfraredDecoder *)calloc(1, sizeof(InfraredDecoder));
    if (d) {
        infrared_decoder_init(d);
    }
    return d;
}

void ir_dec_free(InfraredDecoder *d)
{
    free(d);
}

void ir_dec_init(InfraredDecoder *d)
{
    infrared_decoder_init(d);
}

void ir_dec_set_pad_probe(InfraredDecoder *d, uint32_t floating_blocks,
                          uint16_t probe_dur, uint16_t probe_flt)
{
    infrared_decoder_set_pad_probe(d, floating_blocks, probe_dur, probe_flt);
}

void ir_dec_set_window(InfraredDecoder *d, uint32_t floating_blocks)
{
    infrared_decoder_set_window(d, floating_blocks);
}

void ir_dec_measure_noise(InfraredDecoder *d, const InfraredObservation *obs,
                          unsigned count)
{
    infrared_decoder_measure_noise(d, obs, count);
}

void ir_dec_rearm(InfraredDecoder *d)
{
    infrared_decoder_rearm(d);
}

bool ir_dec_consume(InfraredDecoder *d, const InfraredObservation *obs,
                    unsigned count, unsigned *consumed, InfraredDecodedByte *byte)
{
    return infrared_decoder_consume(d, obs, count, consumed, byte);
}

bool ir_dec_is_idle(const InfraredDecoder *d)
{
    return d->background_ready && !d->receiving_byte && !d->pulse.active;
}

int32_t ir_dec_q_v_allow(const InfraredDecoder *d)
{
    return d->q_v_allow;
}

int32_t ir_dec_effective_q_v(const InfraredDecoder *d)
{
    return d->q_v_rearm > d->q_v_allow ? d->q_v_rearm : d->q_v_allow;
}

uint64_t ir_dec_digest(const InfraredDecoder *d)
{
    const uint8_t *bytes = (const uint8_t *)d;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < INFRARED_DECODER_STATE_BYTES; ++i) {
        h = (h ^ bytes[i]) * 0x100000001b3ull;
    }
    return h;
}

size_t ir_dec_state(const InfraredDecoder *d, uint8_t *out, size_t cap)
{
    size_t n = INFRARED_DECODER_STATE_BYTES < cap ? INFRARED_DECODER_STATE_BYTES : cap;
    memcpy(out, d, n);
    return n;
}

size_t ir_dec_sizeof(void)
{
    return sizeof(InfraredDecoder);
}

void ir_cal_observe(InfraredCalibration *cal, uint32_t longest,
                    bool first_pulled_deadzone)
{
    infrared_calibration_observe(cal, longest, first_pulled_deadzone);
}

void ir_cal_finish_probe(InfraredCalibration *cal)
{
    infrared_calibration_finish_probe(cal);
}

int ir_cal_adapt(InfraredCalibration *cal, uint32_t duration,
                 uint32_t floating_cycles, bool timed_out, bool idle)
{
    return (int)infrared_calibration_adapt(cal, duration, floating_cycles, timed_out, idle);
}

int ir_diode_bias_state(const DiodeBiasWindow windows[3])
{
    return (int)diode_bias_state(windows);
}

unsigned ir_const_calibration_samples(void) { return CALIBRATION_SAMPLES; }
unsigned ir_const_calibration_timeout_us(void) { return CALIBRATION_TIMEOUT_US; }
unsigned ir_const_recharge_unfenced(void) { return RECHARGE_UNFENCED; }
unsigned ir_const_initial_float_blocks(void) { return INFRARED_INITIAL_FLOAT_BLOCKS; }
unsigned ir_const_min_sample_cycles(void) { return INFRARED_MIN_SAMPLE_CYCLES; }
unsigned ir_const_max_quiet_variation(void) { return INFRARED_MAX_QUIET_VARIATION; }
unsigned ir_const_measurement_blocks(void) { return INFRARED_MEASUREMENT_BLOCKS; }
unsigned ir_const_capture_batch(void) { return INFRARED_CAPTURE_BATCH; }
unsigned ir_const_error_acquisition_gap(void) { return INFRARED_ERROR_ACQUISITION_GAP; }
unsigned ir_const_diode_drive_cap(void) { return DIODE_DRIVE_CAP; }
unsigned ir_const_diode_drive_mv(void) { return DIODE_DRIVE_MV; }
