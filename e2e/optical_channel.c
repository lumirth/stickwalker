/* Electrical input to the production decoder. The full firmware journeys
 * execute the Xtensa sampler; this faster sweep explores the circuit separately. */
#include "infrared.h"
#include "infrared_decoder.h"
#include "infrared_calibration.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAYLOAD = 136, CALIBRATION = 4096, MAX_PULSES = 2048 };
typedef struct { double on, off; } Pulse;
typedef struct {
    double capacitance, resistance, trip, ambient, signal, bit, width;
    unsigned seed, stalls;
    // Room light can change between calibration and a transfer, and during it.
    double shift, shift_start, shift_cycles;
    // After a strong flash the diode keeps conducting briefly: a fraction of
    // the flash's current that decays with this time constant, in cycles.
    double tail, tail_cycles;
    // Optional PWM room-lighting interference (e.g. dimmed LEDs / monitors).
    double pwm_hz, pwm_ua;
    // Optional buck/boost supply-rail ripple amplitude on V_trip (volts peak).
    double ripple_v;
    // Optional voltage-dependent BPV10NF PIN junction capacitance Cj(V).
    bool nonlinear_cap;
    // Set when the tail alone keeps the pin saturated until the next bit.
    bool undecodable;
    Pulse pulses[MAX_PULSES];
    unsigned count, cursor;
    double now, traffic_start;
} Channel;

static unsigned random_word(Channel *c)
{
    c->seed ^= c->seed << 13;
    c->seed ^= c->seed >> 17;
    c->seed ^= c->seed << 5;
    return c->seed;
}

static double ambient_at(const Channel *c, double at)
{
    // Room-light ripple plus a hand moving into and then out of the light.
    double ramp = fmax(0, 1 - fabs((at - c->traffic_start) / 480000 - 1));
    double drift = c->shift_cycles ? fmin(1, fmax(0, (at - c->shift_start) / c->shift_cycles)) : 0;
    double pwm = 0;
    if (c->pwm_hz > 0 && c->pwm_ua > 0) {
        double phase = fmod(at * c->pwm_hz / 240000000.0, 1.0);
        if (phase < 0.5) pwm = c->pwm_ua;
    }
    return c->ambient * (1 + c->shift * drift) + (c->ambient >= 15 ? 2.5 : 0.3) * (1 + sin(at * (6.28318530718 * 120 / 240000000)))
        + 0.4 * ramp + pwm;
}

static double node_capacitance(const Channel *c, double v)
{
    if (!c->nonlinear_cap) return c->capacitance;
    // BPV10NF datasheet: Cj(0V) = 11 pF, Cj(3.3V) ~= 4.5 pF. Anchor total
    // node capacitance to c->capacitance at 3.3 V so pad+header stays fixed.
    double cj_3v3 = 11.0 / pow(1.0 + 3.3 / 0.75, 0.42);
    double cj_v = 11.0 / pow(1.0 + fmax(0.0, v) / 0.75, 0.42);
    return fmax(5.0, c->capacitance - cj_3v3 + cj_v);
}

static double discharge(const Channel *c, double v, double cycles, double current, bool pull)
{
    double cap = node_capacitance(c, v);
    double ns = cycles * (1000.0 / 240);
    if (!pull) return v - current * ns / (cap * 1000);
    double offset = current * c->resistance / 1000;
    return (v + offset) * exp(-ns / (c->resistance * cap)) - offset;
}

static double crossing(const Channel *c, double v, double current, bool pull, double trip)
{
    if (v <= trip) return 0;
    double cap = node_capacitance(c, (v + trip) * 0.5);
    if (!pull) return (v - trip) * cap * 240 / current;
    double offset = current * c->resistance / 1000;
    return log((v + offset) / (trip + offset)) * c->resistance * cap * 0.24;
}

static InfraredObservation measure(Channel *c, unsigned blocks)
{
    double release = c->now;
    unsigned stall = c->stalls && random_word(c) % 17 == 0 ? random_word(c) % 31 : 0;
    double pull_at = release + (blocks ? blocks * 36 + 18 : 13) + stall;
    double trip = c->trip + ((int)(random_word(c) % 101) - 50) * 0.0001;
    if (c->ripple_v > 0) {
        // Superposition of JW5712/SY7088 1 MHz PWM, 37 kHz PFM burst, and 120 Hz rail ripple.
        double t = release / 240000000.0;
        trip += c->ripple_v * (0.5 * sin(t * 6.28318530718 * 1000000.0)
                             + 0.35 * sin(t * 6.28318530718 * 37000.0 + 1.1)
                             + 0.15 * sin(t * 6.28318530718 * 120.0 + 2.3));
    }
    double at = release, voltage = 3.3, crossed = release + 1440;
    while (c->cursor < c->count && c->pulses[c->cursor].off <= at) c->cursor++;
    unsigned cursor = c->cursor;
    while (at < release + 1440) {
        bool pull = at >= pull_at;
        double end = pull ? release + 1440 : pull_at;
        double current = ambient_at(c, at);
        if (cursor < c->count) {
            const Pulse *p = &c->pulses[cursor];
            if (at < p->on) end = fmin(end, p->on);
            else { current += c->signal; end = fmin(end, p->off); }
        }
        if (c->tail && cursor && at >= c->pulses[cursor - 1].off) {
            // Short steps keep the decaying tail close to piecewise constant.
            end = fmin(end, at + c->tail_cycles / 8);
            double since = at + (end - at) / 2 - c->pulses[cursor - 1].off;
            current += c->signal * c->tail * exp(-since / c->tail_cycles);
        }
        if (c->pwm_hz > 0 && c->pwm_ua > 0) {
            double half_period = 120000000.0 / c->pwm_hz;
            double next_edge = (floor(at / half_period) + 1.0) * half_period;
            if (next_edge > at) end = fmin(end, next_edge);
        }
        double delta = crossing(c, voltage, current, pull, trip);
        if (at + delta <= end) { crossed = at + delta; break; }
        voltage = discharge(c, voltage, end - at, current, pull);
        at = end;
        if (cursor < c->count && at >= c->pulses[cursor].off) cursor++;
    }
    double last_float = pull_at - 18 - stall;
    bool pulled = !blocks || crossed > last_float;
    double first = pulled ? pull_at + 8 : release + 8;
    double read = first + 2 * ceil(fmax(0, crossed - first) / 2);
    unsigned gap = pulled && read == first ? (unsigned)(first - (blocks ? last_float : release)) : 2;
    unsigned duration = (unsigned)llround(read + 4 - release);
    unsigned floating = pulled ? (unsigned)llround(pull_at - release) : 0;
    InfraredObservation sample = {
        .end_cycle = (uint32_t)llround(read + 4), .duration = duration,
        .sample_gap_cycles = gap,
        .signal_duration = duration - floating + (pulled ? blocks * 36 - (blocks ? 2 : 0) : 0),
        .floating_cycles = floating
    };
    c->now = fmax(release + 224, read + 4 + 52 + (c->stalls && random_word(c) % 17 == 0 ? random_word(c) % 31 : 0));
    return sample;
}

static void send(Channel *c, const unsigned char *bytes, unsigned count, double start)
{
    for (unsigned i = 0; i < count; i++) {
        unsigned serial = 0x200 | (bytes[i] << 1);
        for (unsigned bit = 0; bit < 10; bit++) if (!(serial & (1u << bit))) {
            if (c->count == MAX_PULSES) abort();
            double on = start + (10 * i + bit) * c->bit + (int)(random_word(c) % 49) - 24;
            c->pulses[c->count++] = (Pulse){on, on + c->width};
        }
    }
}

static bool run(Channel c, unsigned number)
{
    unsigned char bytes[PAYLOAD];
    for (unsigned i = 0; i < PAYLOAD; i++) bytes[i] = (unsigned char)(i * 73 + number);
    c.now = number & 8 ? (double)UINT32_MAX - 3000000 : 10000;
    c.traffic_start = 1e12;
    // A peer probe lands during startup, independently of calibration windows.
    unsigned char probe = 0x56;
    send(&c, &probe, 1, c.now + 400000);
    InfraredCalibration calibration = {.floating_blocks = INFRARED_INITIAL_FLOAT_BLOCKS};
    while (!calibration.ready) {
        unsigned longest = 0;
        for (unsigned i = 0; i < 8; i++) {
            InfraredObservation o = measure(&c, calibration.floating_blocks);
            if (o.duration > longest) longest = o.duration;
        }
        infrared_calibration_observe(&calibration, longest);
    }
    InfraredObservation startup[CALIBRATION];
    for (unsigned i = 0; i < CALIBRATION; i++) startup[i] = measure(&c, calibration.floating_blocks);
    InfraredDecoder decoder;
    infrared_decoder_init(&decoder);
    infrared_decoder_measure_noise(&decoder, startup, CALIBRATION);
    for (unsigned at = 0; at < CALIBRATION;) {
        unsigned consumed;
        InfraredDecodedByte byte;
        infrared_decoder_consume(&decoder, startup + at, CALIBRATION - at, &consumed, &byte);
        at += consumed;
    }
    infrared_decoder_rearm(&decoder);
    c.count = c.cursor = 0;
    c.traffic_start = c.now + 60000 + number * 73 % 2083;
    if (c.shift_cycles == 120000) {
        // A lamp or a shadow settles a few milliseconds before the reply.
        c.shift_start = c.now;
        c.traffic_start += 1000000;
    } else if (c.shift_cycles) {
        c.shift_start = c.traffic_start;
    }
    send(&c, bytes, PAYLOAD, c.traffic_start);
    double end = c.traffic_start + PAYLOAD * 10 * c.bit + 300000;
    unsigned received = 0, errors = 0, wrong = 0;
    while (c.now < end) {
        InfraredObservation o = measure(&c, calibration.floating_blocks);
        InfraredDecodedByte byte;
        unsigned consumed;
        if (infrared_decoder_consume(&decoder, &o, 1, &consumed, &byte)) {
            // The startup probe can land after calibration. The packet layer
            // separates it and other idle bursts from the payload.
            if (c.now < c.traffic_start) continue;
            if (byte.errors || received >= PAYLOAD || byte.value != (bytes[received] ^ 0xaa)) errors++;
            if (!byte.errors && received < PAYLOAD && byte.value != (bytes[received] ^ 0xaa)) wrong++;
            received++;
        }
    }
    if (received == PAYLOAD && !errors) return true;
    if (c.undecodable) {
        // The pin carries no information here; a wrong byte the decoder did
        // not flag would be the failure that matters.
        return !wrong;
    }
    printf("channel %u: C=%.0f R=%.0f trip=%.3f ambient=%.1f%+.0f%%%s signal=%.1f bit=%.0f stalls=%u: %u/%u bytes, %u errors (allowance=%u float=%u)\n",
           number, c.capacitance, c.resistance, c.trip, c.ambient, c.shift * 100,
           c.shift_cycles == 120000 ? " before" : c.shift_cycles ? " during" : "", c.signal, c.bit, c.stalls,
           received, PAYLOAD, errors, decoder.jitter_allowance_q8 / 256, calibration.floating_blocks);
    return false;
}

typedef struct { double on, off, scale; } ScaledPulse;

typedef struct {
    double capacitance, resistance, trip, ambient, startup_ambient, signal, bit, width;
    double poll_noise_rms, pfm_spike_v, post_tx_pfm_v, contact_ohm;
    double tail1, tau1, tail2, tau2;
    double self_tx_ua, self_tx_gap_us, battery_droop, hum_60hz_ua;
    bool use_startup_ambient, bursty_stalls, check_no_false_only, nmos_pulldown;
    unsigned seed;
    bool in_burst, cal_phase;
    ScaledPulse pulses[MAX_PULSES];
    unsigned count, cursor;
    double now, traffic_start, tx_end_cycle, last_v;
} SiliconChannel;

static double frand_u(unsigned *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return (double)(*s & 0xffffffu) / 16777216.0;
}

static unsigned sil_rng(SiliconChannel *c)
{
    c->seed ^= c->seed << 13;
    c->seed ^= c->seed >> 17;
    c->seed ^= c->seed << 5;
    return c->seed;
}

static double sil_gauss(SiliconChannel *c)
{
    double u1 = ((sil_rng(c) & 0xffffffu) + 1.0) / 16777217.0;
    double u2 = ((sil_rng(c) & 0xffffffu) + 1.0) / 16777217.0;
    return sqrt(-2.0 * log(u1)) * cos(6.28318530718 * u2);
}

static double sil_cap(const SiliconChannel *c, double v)
{
    double cj_3v3 = 11.0 / pow(1.0 + 3.3 / 0.75, 0.42);
    double cj_v = v >= 0.0
        ? 11.0 / pow(1.0 + v / 0.75, 0.42)
        : 11.0 + fmin(1.0, -v / 0.48) * 20.0;
    return fmax(5.0, c->capacitance - cj_3v3 + cj_v);
}

static double sil_step_v(const SiliconChannel *c, double v, double cycles, double current_ua, bool pull)
{
    double ns = cycles * (1000.0 / 240.0);
    if (!pull) {
        double cap = sil_cap(c, v);
        return fmax(-0.48, v - current_ua * ns / (cap * 1000.0));
    }
    if (c->nmos_pulldown) {
        double v_sat = 1.8;
        double i_sat = 3300.0 / (c->resistance * 1.15);
        double i_pd = 0.0;
        if (v > 0.0) {
            if (v >= v_sat) i_pd = i_sat;
            else {
                double ratio = v / v_sat;
                i_pd = i_sat * (2.0 * ratio - ratio * ratio);
            }
        }
        double cap = sil_cap(c, v);
        return fmax(-0.48, v - (current_ua + i_pd) * ns / (cap * 1000.0));
    }
    double cap = sil_cap(c, v);
    double offset = current_ua * c->resistance / 1000.0;
    return fmax(-0.48, (v + offset) * exp(-ns / (c->resistance * cap)) - offset);
}

static double sil_current(const SiliconChannel *c, double at, unsigned *hint)
{
    double base = (c->cal_phase && c->use_startup_ambient) ? c->startup_ambient : c->ambient;
    double ripple = (base >= 15.0 ? 2.5 : 0.3) * (1.0 + sin(at * (6.28318530718 * 120.0 / 240000000.0)));
    double hum = c->hum_60hz_ua * sin(at * (6.28318530718 * 60.0 / 240000000.0) + 0.7);
    double cur = fmax(0.02, base + ripple + hum);
    unsigned idx = *hint;
    while (idx < c->count && c->pulses[idx].off <= at) idx++;
    *hint = idx;
    if (idx < c->count && at >= c->pulses[idx].on && at < c->pulses[idx].off) {
        cur += c->signal * c->pulses[idx].scale;
    }
    for (int k = (int)idx - 1; k >= 0 && k >= (int)idx - 6; k--) {
        double since = at - c->pulses[k].off;
        if (since >= 0.0) {
            double pk = c->signal * c->pulses[k].scale;
            if (c->tail1 > 0.0 && since < c->tau1 * 12.0) cur += pk * c->tail1 * exp(-since / c->tau1);
            if (c->tail2 > 0.0 && since < c->tau2 * 10.0) cur += pk * c->tail2 * exp(-since / c->tau2);
        }
    }
    return cur;
}

/* Poll-by-poll model of infrared_measure.S on real ESP32-S3 silicon:
 * 14-cycle 80 MHz APB write latency quantized to 3-cycle APB clock, LX7 gap=3,
 * Gilbert-Elliott multi-ms burst stalls, per-poll noise + 51 kHz PFM spikes. */
static InfraredObservation measure_silicon(SiliconChannel *c, unsigned blocks)
{
    if (c->bursty_stalls) {
        if (!c->in_burst && sil_rng(c) % 2000u == 0u) c->in_burst = true;
        else if (c->in_burst && sil_rng(c) % 900u == 0u) c->in_burst = false;
    }
    unsigned stall_rel = 0, stall_pull = 0, stall_loop = 0, stall_rech = 0;
    if (c->bursty_stalls) {
        if (c->in_burst) {
            if (sil_rng(c) % 3u == 0u) stall_rel = 3u + sil_rng(c) % 22u;
            if (sil_rng(c) % 2u == 0u) stall_pull = 4u + sil_rng(c) % 25u;
            if (sil_rng(c) % 4u == 0u) stall_loop = 1u + sil_rng(c) % 6u;
            if (sil_rng(c) % 3u == 0u) stall_rech = 4u + sil_rng(c) % 22u;
        } else {
            if (sil_rng(c) % 25u == 0u) stall_pull = sil_rng(c) % 14u;
            if (sil_rng(c) % 20u == 0u) stall_loop = sil_rng(c) % 4u;
        }
    }
    double a7 = c->now;
    double release = ceil((a7 + 14.0 + stall_rel) / 3.0) * 3.0;
    unsigned flt_reads = blocks ? blocks * 18u - 1u : 0u;
    unsigned pull_reads = (40u - blocks) * 18u - 3u;
    while (c->cursor < c->count && c->pulses[c->cursor].off + 40000.0 < release) c->cursor++;
    unsigned hint = c->cursor;
    // Finite ~130 ns (.Lrecharge) drive through ESP32-S3 PMOS R_ON (~40 ohm) + CN2 contact resistance.
    double r_drv = 40.0 + c->contact_ohm;
    double rech_cur = sil_current(c, release - 16.0, &hint);
    double v_eq = fmax(-0.48, 3.3 - rech_cur * 1e-6 * r_drv);
    double tau_ns = fmax(0.5, r_drv * 1e-3 * sil_cap(c, c->last_v));
    double voltage = v_eq + (c->last_v - v_eq) * exp(-130.0 / tau_ns);
    double at = release;

    if (blocks > 0) {
        unsigned total_flt = flt_reads + 1u;
        for (unsigned p = 0; p < total_flt; p++) {
            double poll_t = release + 6.0 + p * 2.0 + (p == flt_reads ? stall_loop : 0.0);
            if (poll_t > at) {
                double dt = poll_t - at;
                double cur = sil_current(c, at + dt * 0.5, &hint);
                voltage = sil_step_v(c, voltage, dt, cur, false);
                at = poll_t;
            }
            double nv = c->poll_noise_rms > 0.0 ? c->poll_noise_rms * sil_gauss(c) : 0.0;
            if (c->pfm_spike_v > 0.0 && fmod(poll_t, 4695.0) < 120.0) nv += c->pfm_spike_v;
            if (c->post_tx_pfm_v > 0.0 && c->tx_end_cycle > 0.0) {
                double since_us = (poll_t - c->tx_end_cycle) / 240.0;
                if (since_us >= 800.0 && since_us <= 8000.0 && fmod(poll_t, 4800.0) < 160.0) {
                    nv += c->post_tx_pfm_v;
                }
            }
            if (voltage + nv <= c->trip) {
                double a9 = poll_t + 4.0 + (p > 0 && p < flt_reads ? 1.0 : 0.0);
                unsigned dur = (unsigned)llround(a9 - release);
                unsigned gap = p == 0 ? (unsigned)llround((a9 - a7) - 4.0)
                    : p == flt_reads ? 5u : 3u + stall_loop;
                if (gap < 2u) gap = 2u;
                if (gap > 255u) gap = 255u;
                c->last_v = sil_step_v(c, voltage, 12.0, sil_current(c, a9, &hint), false);
                c->now = fmax(release + 224.0, a9 + 52.0 + stall_rech);
                return (InfraredObservation){
                    .end_cycle = (uint32_t)llround(a9), .duration = (uint16_t)dur,
                    .flags = 0, .sample_gap_cycles = (uint8_t)gap,
                    .signal_duration = (uint16_t)dur, .floating_cycles = 0
                };
            }
        }
    }

    double a7_pull = at + 2.0;
    double pull_at = ceil((a7_pull + 14.0 + stall_pull) / 3.0) * 3.0;
    while (at < pull_at) {
        double step = fmin(pull_at - at, 8.0);
        double cur = sil_current(c, at + step * 0.5, &hint);
        voltage = sil_step_v(c, voltage, step, cur, false);
        at += step;
    }
    unsigned floating = (unsigned)llround(pull_at - release);
    for (unsigned p = 0; p <= pull_reads; p++) {
        double poll_t = pull_at + 4.0 + p * 2.0 + (p > 0 ? stall_loop : 0.0);
        if (poll_t > at) {
            double dt = poll_t - at;
            double cur = sil_current(c, at + dt * 0.5, &hint);
            voltage = sil_step_v(c, voltage, dt, cur, true);
            at = poll_t;
        }
        double nv = c->poll_noise_rms > 0.0 ? c->poll_noise_rms * sil_gauss(c) : 0.0;
        if (c->pfm_spike_v > 0.0 && fmod(poll_t, 4695.0) < 120.0) nv += c->pfm_spike_v;
        if (c->post_tx_pfm_v > 0.0 && c->tx_end_cycle > 0.0) {
            double since_us = (poll_t - c->tx_end_cycle) / 240.0;
            if (since_us >= 800.0 && since_us <= 8000.0 && fmod(poll_t, 4800.0) < 160.0) {
                nv += c->post_tx_pfm_v;
            }
        }
        if (voltage + nv <= c->trip) {
            double a9 = poll_t + 4.0 + (p > 0 ? 1.0 : 0.0);
            unsigned dur = (unsigned)llround(a9 - release);
            int g = p == 0 ? (int)llround((a9 - a7_pull) - (blocks ? 2.0 : 4.0)) : (int)(3u + stall_loop);
            unsigned gap = g < 2 ? 2u : (g > 255 ? 255u : (unsigned)g);
            unsigned sig = dur - floating + flt_reads * 2u;
            c->last_v = sil_step_v(c, voltage, 12.0, sil_current(c, a9, &hint), true);
            c->now = fmax(release + 224.0, a9 + 52.0 + stall_rech);
            return (InfraredObservation){
                .end_cycle = (uint32_t)llround(a9), .duration = (uint16_t)dur,
                .flags = 0, .sample_gap_cycles = (uint8_t)gap,
                .signal_duration = (uint16_t)sig, .floating_cycles = (uint16_t)floating
            };
        }
    }
    double a9 = pull_at + 4.0 + pull_reads * 2.0 + 6.0;
    unsigned dur = (unsigned)llround(a9 - release);
    unsigned sig = dur - floating + flt_reads * 2u;
    c->last_v = voltage;
    c->now = a9 + 52.0 + stall_rech;
    return (InfraredObservation){
        .end_cycle = (uint32_t)llround(a9), .duration = (uint16_t)dur,
        .flags = INFRARED_ERROR_ACQUISITION_GAP, .sample_gap_cycles = 0,
        .signal_duration = (uint16_t)sig, .floating_cycles = (uint16_t)floating
    };
}

static unsigned run_silicon(SiliconChannel c, unsigned payload_len, uint16_t *min_margin_out)
{
    unsigned char bytes[PAYLOAD];
    for (unsigned i = 0; i < payload_len; i++) bytes[i] = (unsigned char)(i * 73 + c.seed);
    c.now = 10000.0;
    c.last_v = 3.3;
    c.tx_end_cycle = 0.0;
    c.cal_phase = true;
    c.count = c.cursor = 0;

    InfraredCalibration cal = {.floating_blocks = INFRARED_INITIAL_FLOAT_BLOCKS};
    while (!cal.ready) {
        unsigned longest = 0;
        for (unsigned i = 0; i < 8; i++) {
            InfraredObservation o = measure_silicon(&c, cal.floating_blocks);
            if (o.duration > longest) longest = o.duration;
        }
        infrared_calibration_observe(&cal, longest);
    }
    InfraredObservation startup[CALIBRATION];
    for (unsigned i = 0; i < CALIBRATION; i++) startup[i] = measure_silicon(&c, cal.floating_blocks);
    InfraredDecoder dec;
    infrared_decoder_init(&dec);
    infrared_decoder_measure_noise(&dec, startup, CALIBRATION);
    for (unsigned at = 0; at < CALIBRATION;) {
        unsigned consumed;
        InfraredDecodedByte b;
        infrared_decoder_consume(&dec, startup + at, CALIBRATION - at, &consumed, &b);
        at += consumed;
    }
    infrared_decoder_rearm(&dec);

    c.cal_phase = false;
    c.count = c.cursor = 0;
    if (c.self_tx_ua > 0.0) {
        double tx_end = c.now - 12000.0;
        c.tx_end_cycle = tx_end;
        for (int k = 0; k < 20; k++) {
            double on = tx_end - (20 - k) * 2083.0;
            c.pulses[c.count++] = (ScaledPulse){on, on + 390.0, c.self_tx_ua / c.signal};
        }
        c.traffic_start = tx_end + c.self_tx_gap_us * 240.0;
    } else {
        c.traffic_start = c.now + (c.use_startup_ambient ? 240000.0 * 8.0 : 80000.0) + (c.seed % 2083u);
        if (c.post_tx_pfm_v > 0.0) c.tx_end_cycle = c.traffic_start - 900.0 * 240.0;
    }
    for (unsigned i = 0; i < payload_len; i++) {
        double scale = 1.0 - c.battery_droop * ((double)i / (double)(payload_len > 1 ? payload_len - 1 : 1));
        unsigned serial = 0x200u | (bytes[i] << 1);
        for (unsigned bit = 0; bit < 10; bit++) {
            if (!(serial & (1u << bit)) && c.count < MAX_PULSES) {
                double on = c.traffic_start + (10 * i + bit) * c.bit + (int)(sil_rng(&c) % 49u) - 24;
                c.pulses[c.count++] = (ScaledPulse){on, on + c.width, scale};
            }
        }
    }
    double end = c.traffic_start + payload_len * 10 * c.bit + 300000.0;
    unsigned rx = 0, errors = 0, wrong = 0;
    uint16_t min_margin = UINT16_MAX;
    uint8_t pending_flags = 0;
    while (c.now < end) {
        InfraredObservation o = measure_silicon(&c, cal.floating_blocks);
        o.flags |= pending_flags;
        pending_flags = 0;
        InfraredDecodedByte b;
        unsigned consumed;
        bool got = infrared_decoder_consume(&dec, &o, 1, &consumed, &b);
        if (!got || (b.errors & INFRARED_ERROR_ACQUISITION_GAP)) {
            bool idle = !dec.receiving_byte && !dec.pulse.active;
            bool timed_out = (o.flags & INFRARED_ERROR_ACQUISITION_GAP) != 0;
            if (infrared_calibration_adapt(&cal, o.duration, timed_out, idle)) {
                pending_flags |= INFRARED_OBSERVATION_RECONFIGURE;
            }
        }
        if (got) {
            if (c.now < c.traffic_start) continue;
            if (b.weak_margin < min_margin) min_margin = b.weak_margin;
            if (b.errors || rx >= payload_len || b.value != (bytes[rx] ^ 0xaa)) errors++;
            if (!b.errors && rx < payload_len && b.value != (bytes[rx] ^ 0xaa)) wrong++;
            rx++;
        }
    }
    if (min_margin_out) *min_margin_out = min_margin;
    if (c.check_no_false_only) return wrong;
    return errors + (rx != payload_len ? (rx < payload_len ? payload_len - rx : rx - payload_len) : 0u);
}

int main(void)
{
    const double capacitance[] = {10, 19, 50}, resistance[] = {30, 45, 80};
    const double trip[] = {1.2, 1.55, 2.0}, signal[] = {28.5, 100, 500};
    unsigned cases = 0, failures = 0, undecodable = 0;
    for (unsigned c = 0; c < 3; c++) for (unsigned r = 0; r < 3; r++)
    for (unsigned t = 0; t < 3; t++) for (unsigned s = 0; s < 3; s++)
    for (unsigned environment = 0; environment < 8; environment++) {
        Channel channel = {.capacitance = capacitance[c], .resistance = resistance[r],
            .trip = trip[t], .signal = signal[s], .ambient = (double[]){0.1, 1.5, 15, 20}[environment / 2],
            .bit = environment & 1 ? 2100 : 2065, .width = environment & 1 ? 390 : 350,
            .stalls = environment & 1, .seed = 0x9e3779b9u + cases};
        if (!run(channel, cases++)) failures++;
        const double changes[][2] = {{0.1, 120000}, {-0.1, 120000}, {0.2, 3000000}, {-0.2, 3000000}};
        for (unsigned k = 0; k < 4; k++) {
            Channel changed = channel;
            changed.shift = changes[k][0];
            changed.shift_cycles = changes[k][1];
            changed.seed ^= 0x5a5a + k;
            if (!run(changed, cases++)) failures++;
        }
    }
    // Exercise the sensitivity paths separately from the independent component
    // extremes above: the same received current does not yield the same voltage
    // signal for every possible C/R/input-threshold combination.
    for (unsigned phase = 0; phase < 256; phase++) {
        Channel weak = {.capacitance = 19, .resistance = 45, .trip = 1.55,
            .ambient = phase & 1 ? 1.5 : 0.1, .signal = 3.5,
            .bit = (double[]){2065, 2071, 2083, 2100}[(phase / 2) % 4], .width = phase & 1 ? 390 : 350,
            .stalls = 1, .seed = 0x91e10da5u + phase};
        if (!run(weak, cases++)) failures++;
    }
    // A flash bright enough to saturate the pin, followed by the diode's
    // recovery tail. Fitted to a close-range DS capture (next measurement about
    // 90 cycles short, the one after about 10), the tail starts near 17% of a
    // 160 uA flash and decays with a 300-cycle time constant. Sweep half to
    // twice that share and two thirds to one and a half times that decay, for
    // flashes up to sixty times as strong.
    for (unsigned strength = 0; strength < 4; strength++)
    for (unsigned share = 0; share < 3; share++)
    for (unsigned length = 0; length < 3; length++)
    for (unsigned variant = 0; variant < 6; variant++) {
        Channel strong = {.capacitance = 19, .resistance = 45, .trip = 1.55,
            .ambient = (double[]){0.1, 1.5, 20.0}[variant % 3], .signal = (double[]){160, 500, 2000, 10000}[strength],
            .tail = (double[]){0.08, 0.17, 0.34}[share], .tail_cycles = (double[]){200, 300, 450}[length],
            .bit = variant >= 3 ? 2100 : 2065, .width = variant & 1 ? 390 : 350,
            .stalls = 1, .seed = 0x7f4a7c15u + cases};
        // The current that ends a 12-block floating phase by itself, in uA.
        double saturating = strong.capacitance * (3.3 - strong.trip) * 240 / ((12 * 36 + 18) * 1000) * 1000;
        double tail_start = strong.signal * strong.tail;
        strong.undecodable = tail_start > saturating &&
            strong.tail_cycles * log(tail_start / saturating) + strong.width > strong.bit - 26;
        undecodable += strong.undecodable;
        if (!run(strong, cases++)) failures++;
    }
    // Sweep peer UART baud skew (+/-1.5%), stretched/narrowed optical pulses
    // (1.35..2.35 us), and nonlinear BPV10NF junction capacitance Cj(V).
    const double widths[] = {324, 390, 480, 564}, bauds[] = {2052, 2083, 2114};
    for (unsigned wi = 0; wi < 4; wi++)
    for (unsigned bi = 0; bi < 3; bi++)
    for (unsigned si = 0; si < 3; si++) {
        Channel extreme = {.capacitance = 19, .resistance = 45, .trip = 1.55,
            .ambient = si == 2 ? 15.0 : 1.5,
            .signal = (double[]){3.5, 28.5, 500.0}[si],
            .tail = si == 2 ? 0.17 : 0.0, .tail_cycles = 300,
            .bit = bauds[bi], .width = widths[wi],
            .nonlinear_cap = true, .stalls = 1, .seed = 0x3c6ef372u + cases};
        if (!run(extreme, cases++)) failures++;
    }
    // Sweep 1..20 kHz PWM-dimmed room LED / monitor lighting interference.
    const double pwm_freqs[] = {1000, 4000, 10000, 20000}, pwm_amps[] = {0.5, 1.5};
    for (unsigned fi = 0; fi < 4; fi++)
    for (unsigned ai = 0; ai < 2; ai++)
    for (unsigned si = 0; si < 3; si++) {
        double weak_sig = ai == 0 ? 6.0 : 15.0;
        Channel lit = {.capacitance = 19, .resistance = 45, .trip = 1.55,
            .ambient = 1.5, .signal = (double[]){weak_sig, 28.5, 500.0}[si],
            .tail = si == 2 ? 0.17 : 0.0, .tail_cycles = 300,
            .pwm_hz = pwm_freqs[fi], .pwm_ua = pwm_amps[ai],
            .bit = (fi & 1) ? 2114 : 2052, .width = 390,
            .nonlinear_cap = true, .stalls = 1, .seed = 0xa54ff53au + cases};
        if (!run(lit, cases++)) failures++;
    }
    // Crossed silicon corners (C x R x V_trip) at 15 uA (all 36 corners) and
    // 6 uA (all 35 non-Nyquist-capped corners, excluding C=50 R=80 trip=1.1).
    const double corner_c[] = {10, 19, 35, 50};
    for (unsigned ci = 0; ci < 4; ci++)
    for (unsigned ri = 0; ri < 3; ri++)
    for (unsigned ti = 0; ti < 3; ti++) {
        bool nyquist_extreme = (ci == 3 && ri == 2 && ti == 0);
        Channel corner = {.capacitance = corner_c[ci], .resistance = resistance[ri],
            .trip = (double[]){1.1, 1.55, 2.0}[ti], .ambient = 1.5,
            .signal = nyquist_extreme ? 15.0 : 6.0,
            .bit = (ci ^ ri ^ ti) & 1 ? 2114 : 2052, .width = 390,
            .nonlinear_cap = true, .stalls = 1, .seed = 0x510e527fu + cases};
        if (!run(corner, cases++)) failures++;
    }
    // Sweep JW5712/SY7088 buck/boost supply-rail V_trip ripple (+/-15 mV = 30 mVpp
    // and +/-25 mV = 50 mVpp at 1 MHz PWM + 37 kHz PFM + 120 Hz).
    const double ripples[] = {0.015, 0.025};
    for (unsigned ri = 0; ri < 2; ri++)
    for (unsigned bi = 0; bi < 2; bi++)
    for (unsigned si = 0; si < 3; si++)
    for (unsigned ai = 0; ai < 2; ai++) {
        Channel rip = {.capacitance = 19, .resistance = 45, .trip = 1.55,
            .ambient = ai == 0 ? 0.1 : 1.5,
            .signal = (double[]){ri == 0 ? 6.0 : 10.0, 28.5, 500.0}[si],
            .tail = si == 2 ? 0.17 : 0.0, .tail_cycles = 300,
            .ripple_v = ripples[ri],
            .bit = bi == 0 ? 2052 : 2114, .width = 390,
            .nonlinear_cap = true, .stalls = 1, .seed = 0x1f83d9abu + cases};
        if (!run(rip, cases++)) failures++;
    }
    printf("Optical circuit sweep: %u cases, %u failed (%u physically undecodable, checked for false bytes)\n",
           cases, failures, undecodable);
    if (failures) return 1;

    /* Silicon-rough poll-by-poll adversarial suite + evolutionary falsifier. */
    unsigned adv_cases = 0, adv_failures = 0;
    const SiliconChannel base = {
        .capacitance = 19, .resistance = 45, .trip = 1.55,
        .ambient = 1.5, .signal = 28.5, .bit = 2083, .width = 390,
        .bursty_stalls = true
    };
    // 1. Daylight with real 14-cycle APB release timing (20..160 uA ambient).
    const double day_amb[] = {20, 40, 80, 150, 160};
    for (unsigned i = 0; i < 5; i++) {
        for (unsigned t = 0; t < 4; t++) {
            SiliconChannel s = base;
            s.ambient = day_amb[i]; s.signal = 60.0; s.seed = 0x1000u + adv_cases * 97u;
            unsigned e = run_silicon(s, PAYLOAD, NULL);
            if (e) { printf("FAIL daylight amb=%.0f t=%u err=%u\n", day_amb[i], t, e); adv_failures++; }
            adv_cases++;
        }
    }
    // 2. "Press Connect, then aim" frozen-calibration jumps (dark<->lamp on SlowPad & NomPad).
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel a = base;
        a.capacitance = 50; a.resistance = 80; a.trip = 1.2;
        a.use_startup_ambient = true; a.startup_ambient = 0.1; a.ambient = 15.0; a.signal = 10.0;
        a.seed = 0x2000u + t * 131u;
        if (run_silicon(a, PAYLOAD, NULL)) { printf("FAIL aim dark->room SlowPad t=%u\n", t); adv_failures++; }
        adv_cases++;

        SiliconChannel b = base;
        b.capacitance = 50; b.resistance = 80; b.trip = 1.15;
        b.use_startup_ambient = true; b.startup_ambient = 35.0; b.ambient = 0.1; b.signal = 28.5;
        b.seed = 0x2100u + t * 131u;
        if (run_silicon(b, PAYLOAD, NULL)) { printf("FAIL aim lamp->dark SlowPad t=%u\n", t); adv_failures++; }
        adv_cases++;

        SiliconChannel d = base;
        d.use_startup_ambient = true; d.startup_ambient = 35.0; d.ambient = 0.5; d.signal = 5.5;
        d.seed = 0x2200u + t * 131u;
        if (run_silicon(d, PAYLOAD, NULL)) { printf("FAIL aim lamp->shadow NomPad t=%u\n", t); adv_failures++; }
        adv_cases++;
    }
    // 3. Per-poll Gaussian noise + 51 kHz PFM spikes, dual-tau 940 nm tails, self-TX,
    //    stretched close-range pulses (2.5..4.0 us), 60 Hz finger hum, and CR2032 droop.
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel pfm = base;
        pfm.signal = 5.0; pfm.poll_noise_rms = 0.003; pfm.pfm_spike_v = 0.035;
        pfm.seed = 0x3000u + t * 157u;
        if (run_silicon(pfm, PAYLOAD, NULL)) { printf("FAIL per-poll noise+PFM t=%u\n", t); adv_failures++; }
        adv_cases++;

        SiliconChannel tail = base;
        tail.signal = 5000.0; tail.tail1 = 0.17; tail.tau1 = 300.0; tail.tail2 = 0.05; tail.tau2 = 2400.0;
        tail.seed = 0x3100u + t * 157u;
        if (run_silicon(tail, PAYLOAD, NULL)) { printf("FAIL 940nm dual-tau tail t=%u\n", t); adv_failures++; }
        adv_cases++;

        SiliconChannel selftx = base;
        selftx.signal = 6.0; selftx.tail1 = 0.17; selftx.tau1 = 300.0; selftx.tail2 = 0.06; selftx.tau2 = 3600.0;
        selftx.self_tx_ua = 5000.0; selftx.self_tx_gap_us = 140.0;
        selftx.seed = 0x3200u + t * 157u;
        if (run_silicon(selftx, PAYLOAD, NULL)) { printf("FAIL self-TX 5mA -> 140us reply t=%u\n", t); adv_failures++; }
        adv_cases++;

        SiliconChannel stretch = base;
        stretch.width = 960.0; stretch.signal = 500.0; stretch.tail1 = 0.17; stretch.tau1 = 300.0;
        stretch.seed = 0x3300u + t * 157u;
        if (run_silicon(stretch, PAYLOAD, NULL)) { printf("FAIL 4.0us stretched pulse t=%u\n", t); adv_failures++; }
        adv_cases++;

        SiliconChannel hum = base;
        hum.signal = 5.0; hum.hum_60hz_ua = 1.2; hum.seed = 0x3400u + t * 157u;
        if (run_silicon(hum, PAYLOAD, NULL)) { printf("FAIL 60Hz finger hum t=%u\n", t); adv_failures++; }
        adv_cases++;

        SiliconChannel droop = base;
        droop.signal = 6.5; droop.battery_droop = 0.40; droop.seed = 0x3500u + t * 157u;
        if (run_silicon(droop, PAYLOAD, NULL)) { printf("FAIL CR2032 droop t=%u\n", t); adv_failures++; }
        adv_cases++;

        // Beyond-cliff zero-silent-corruption invariant (blinding 500 uA sun).
        SiliconChannel sun = base;
        sun.ambient = 500.0; sun.signal = 60.0; sun.check_no_false_only = true;
        sun.seed = 0x3600u + t * 157u;
        if (run_silicon(sun, PAYLOAD, NULL)) { printf("FAIL silent corruption in 500uA sun t=%u\n", t); adv_failures++; }
        adv_cases++;

        // Nonlinear ESP32-S3 NMOS pull-down + post-TX SY7088 boost PFM recharge bursts.
        SiliconChannel nmos = base;
        nmos.nmos_pulldown = true; nmos.signal = 6.0; nmos.post_tx_pfm_v = 0.015;
        nmos.poll_noise_rms = 0.002; nmos.seed = 0x3700u + t * 157u;
        if (run_silicon(nmos, PAYLOAD, NULL)) { printf("FAIL NMOS+post-TX PFM t=%u\n", t); adv_failures++; }
        adv_cases++;

        // Loose/oxidized CN2 header (400 ohm contact) + 50 pF + -0.48 V close-range forward clamp.
        SiliconChannel loose = base;
        loose.nmos_pulldown = true; loose.capacitance = 50.0; loose.contact_ohm = 400.0;
        loose.signal = 3000.0; loose.tail1 = 0.17; loose.tau1 = 300.0; loose.tail2 = 0.04; loose.tau2 = 1800.0;
        loose.seed = 0x3800u + t * 157u;
        if (run_silicon(loose, PAYLOAD, NULL)) { printf("FAIL loose CN2 400ohm + 3mA clamp t=%u\n", t); adv_failures++; }
        adv_cases++;
    }
    // Finger-proximity stray capacitance sweep (70..100 pF) under NMOS pull-down.
    const double prox_c[] = {70.0, 85.0, 100.0};
    for (unsigned ci = 0; ci < 3; ci++) {
        for (unsigned t = 0; t < 2; t++) {
            SiliconChannel prox = base;
            prox.nmos_pulldown = true; prox.capacitance = prox_c[ci];
            prox.signal = 28.5; prox.seed = 0x3900u + ci * 100u + t * 41u;
            if (run_silicon(prox, PAYLOAD, NULL)) {
                printf("FAIL proximity C=%.0fpF t=%u\n", prox_c[ci], t);
                adv_failures++;
            }
            adv_cases++;
        }
    }

    // 4. Automated (mu+lambda) Evolutionary Falsifier hunting continuous worst-case seams
    //    across the 11-dimensional physical envelope (200 adversarial trajectories).
    typedef struct { double g[11]; double score; unsigned err; } Candidate;
    enum { MU = 8, LAMBDA = 16, GENS = 12 };
    Candidate pop[MU + LAMBDA];
    unsigned fseed = 0xdeadbeefu;
    unsigned falsifier_evals = 0, falsifier_hits = 0;
    for (unsigned i = 0; i < MU; i++) {
        for (unsigned j = 0; j < 11; j++) pop[i].g[j] = frand_u(&fseed);
        pop[i].score = -1.0; pop[i].err = 0;
    }
    for (unsigned gen = 0; gen < GENS; gen++) {
        unsigned start_idx = gen == 0 ? 0 : MU;
        unsigned total = gen == 0 ? MU : MU + LAMBDA;
        double sigma = 0.25 * (1.0 - 0.7 * ((double)gen / GENS));
        for (unsigned i = start_idx; i < total; i++) {
            if (gen > 0) {
                unsigned parent = i % MU;
                for (unsigned j = 0; j < 11; j++) {
                    double r1 = frand_u(&fseed);
                    double r2 = frand_u(&fseed);
                    double v = pop[parent].g[j] + (r1 - r2) * sigma;
                    if (v < 0.0) v = 0.0;
                    if (v > 1.0) v = 1.0;
                    pop[i].g[j] = v;
                }
            }
            const double *g = pop[i].g;
            SiliconChannel ev = base;
            ev.nmos_pulldown = (falsifier_evals & 1u) != 0;
            ev.contact_ohm = 40.0 + g[10] * 320.0;        // 40..360 ohm CN2 contact
            ev.post_tx_pfm_v = g[9] * 0.014;              // 0..14 mV post-TX PFM bursts
            ev.capacitance = 10.0 + g[0] * 35.0;          // 10..45 pF
            ev.resistance = 30.0 + g[1] * 50.0;           // 30..80 kOhm
            ev.trip = 1.15 + g[2] * 0.80;                 // 1.15..1.95 V
            ev.use_startup_ambient = true;
            ev.startup_ambient = 0.1 * pow(400.0, g[3]);  // 0.1..40 uA startup
            ev.ambient = 0.1 * pow(400.0, g[4]);          // 0.1..40 uA runtime
            ev.signal = 25.0 * pow(80.0, g[5]);           // 25..2000 uA
            ev.width = 345.0 + g[6] * 380.0;              // 1.44..3.02 us
            ev.bit = 2056.0 + g[7] * 54.0;                // +/-1.3% baud
            ev.poll_noise_rms = g[8] * 0.0025;            // 0..2.5 mVrms per poll
            ev.pfm_spike_v = g[9] * 0.030;                // 0..30 mV PFM spike
            if (ev.signal >= 160.0) {
                ev.tail1 = 0.17; ev.tau1 = 300.0;
                ev.tail2 = g[10] * 0.04; ev.tau2 = 1800.0;
            }
            ev.seed = 0x50000u + falsifier_evals * 263u;
            uint16_t min_m = UINT16_MAX;
            unsigned err = run_silicon(ev, 48, &min_m);
            falsifier_evals++;
            pop[i].err = err;
            pop[i].score = (double)err * 100000.0 + (double)(UINT16_MAX - min_m);
            if (err) {
                falsifier_hits++;
                printf("FALSIFIED eval %u: C=%.1f R=%.1f trip=%.2f amb=%.1f->%.1f sig=%.1f w=%.0f bit=%.0f nv=%.2fmV pfm=%.0fmV err=%u\n",
                       falsifier_evals, ev.capacitance, ev.resistance, ev.trip,
                       ev.startup_ambient, ev.ambient, ev.signal, ev.width, ev.bit,
                       ev.poll_noise_rms * 1000.0, ev.pfm_spike_v * 1000.0, err);
            }
        }
        // Keep top MU hardest candidates (highest score)
        for (unsigned a = 0; a < total; a++) {
            for (unsigned b = a + 1; b < total; b++) {
                if (pop[b].score > pop[a].score) {
                    Candidate tmp = pop[a]; pop[a] = pop[b]; pop[b] = tmp;
                }
            }
        }
    }
    printf("Silicon-rough adversarial suite: %u cases, %u failed; evolutionary falsifier: %u trajectories, %u counterexamples\n",
           adv_cases, adv_failures, falsifier_evals, falsifier_hits);
    if (adv_failures || falsifier_hits) return 1;

    if (getenv("STICK_RANGE")) {
        const double intensity[] = {40, 500}, distance[] = {0.5, 1, 2, 5, 10, 20, 30, 50, 70, 100};
        for (unsigned i = 0; i < 2; i++) {
            printf("%3.0f mW/sr:", intensity[i]);
            for (unsigned d = 0; d < sizeof(distance) / sizeof(*distance); d++) {
                double current = intensity[i] * 55 / (distance[d] * distance[d]);
                unsigned passed = 0;
                for (unsigned phase = 0; phase < 16; phase++) {
                    Channel link = {.capacitance = 19, .resistance = 45, .trip = 1.55,
                        .ambient = phase & 1 ? 1.5 : 0.1, .signal = current,
                        .tail = 0.17, .tail_cycles = 300,
                        .bit = (double[]){2065, 2083, 2100, 2071}[phase % 4], .width = phase & 2 ? 390 : 350,
                        .stalls = 1, .seed = 0x2545f491u + phase * 977 + d};
                    passed += run(link, 100000 + phase);
                }
                printf(" %gcm:%u/16", distance[d], passed);
            }
            printf("\n");
        }
    }
    return 0;
}
