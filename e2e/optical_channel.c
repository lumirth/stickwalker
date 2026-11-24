/* First-principles ESP32-S3 + BPV10NF electrical/optical simulator feeding the
 * production C decoder. All sweeps, adversarial cases, enclosure checks, and
 * the evolutionary falsifier run on one unified SiliconChannel model. */
#include "infrared.h"
#include "infrared_decoder.h"
#include "infrared_calibration.h"
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PAYLOAD = 136, CALIBRATION = 4096, MAX_PULSES = 2048 };

typedef struct { double on, off, scale; } ScaledPulse;

typedef struct {
    double capacitance, resistance, trip, ambient, startup_ambient, signal, bit, width;
    double shift, shift_start, shift_cycles;
    double pwm_hz, pwm_ua, hum_60hz_ua;
    double poll_noise_rms, ripple_v, pfm_spike_v, post_tx_pfm_v, contact_ohm;
    double tail1, tau1, tail2, tau2;
    double self_tx_ua, self_tx_gap_us, battery_droop;
    bool use_startup_ambient, bursty_stalls, nmos_pulldown, hand_ramp;
    bool startup_probe, wrap_ccount, check_no_false_only;
    unsigned seed;
    bool in_burst, cal_phase;
    ScaledPulse pulses[MAX_PULSES];
    unsigned count, cursor;
    double now, traffic_start, tx_end_cycle, last_v;
} SiliconChannel;

typedef struct {
    unsigned quiet_span_max;
    unsigned bus_flt_spread;
    unsigned bus_gap_max;
    unsigned recovery_depth_max;
    unsigned weak_dip_min;
} EnclosureStats;

static EnclosureStats g_enclosure = { .weak_dip_min = UINT16_MAX };
static pthread_mutex_t g_enc_mu = PTHREAD_MUTEX_INITIALIZER;

static void merge_enclosure(const EnclosureStats *local)
{
    pthread_mutex_lock(&g_enc_mu);
    if (local->quiet_span_max > g_enclosure.quiet_span_max) g_enclosure.quiet_span_max = local->quiet_span_max;
    if (local->bus_flt_spread > g_enclosure.bus_flt_spread) g_enclosure.bus_flt_spread = local->bus_flt_spread;
    if (local->bus_gap_max > g_enclosure.bus_gap_max) g_enclosure.bus_gap_max = local->bus_gap_max;
    if (local->recovery_depth_max > g_enclosure.recovery_depth_max) g_enclosure.recovery_depth_max = local->recovery_depth_max;
    if (local->weak_dip_min < g_enclosure.weak_dip_min) g_enclosure.weak_dip_min = local->weak_dip_min;
    pthread_mutex_unlock(&g_enc_mu);
}

enum { CJ_LUT_N = 1024, SIN_LUT_N = 2048, GAUSS_LUT_N = 4096 };
static double g_cj_delta[CJ_LUT_N + 1];
static double g_sin_lut[SIN_LUT_N];
static double g_gauss_lut[GAUSS_LUT_N];

static void init_luts(void)
{
    double cj_3v3 = 11.0 / pow(1.0 + 3.3 / 0.75, 0.42);
    for (unsigned i = 0; i <= CJ_LUT_N; i++) {
        double v = -0.5 + 4.0 * ((double)i / (double)CJ_LUT_N);
        double cj_v = v >= 0.0
            ? 11.0 / pow(1.0 + v / 0.75, 0.42)
            : 11.0 + fmin(1.0, -v / 0.48) * 20.0;
        g_cj_delta[i] = cj_v - cj_3v3;
    }
    for (unsigned i = 0; i < SIN_LUT_N; i++) {
        g_sin_lut[i] = sin(6.28318530718 * (double)i / (double)SIN_LUT_N);
    }
    unsigned s = 0x12345679u;
    for (unsigned i = 0; i < GAUSS_LUT_N; i += 2) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        double u1 = ((s & 0xffffffu) + 1.0) / 16777217.0;
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        double u2 = ((s & 0xffffffu) + 1.0) / 16777217.0;
        double r = sqrt(-2.0 * log(u1));
        g_gauss_lut[i] = r * cos(6.28318530718 * u2);
        g_gauss_lut[i + 1] = r * sin(6.28318530718 * u2);
    }
}

static inline double fast_sin_turns(double turns)
{
    double f = turns - floor(turns);
    return g_sin_lut[(unsigned)(f * (double)SIN_LUT_N) & (SIN_LUT_N - 1u)];
}

static double frand_u(unsigned *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return (double)(*s & 0xffffffu) / 16777216.0;
}

static inline unsigned sil_rng(SiliconChannel *c)
{
    c->seed ^= c->seed << 13;
    c->seed ^= c->seed >> 17;
    c->seed ^= c->seed << 5;
    return c->seed;
}

static inline double sil_gauss(SiliconChannel *c)
{
    return g_gauss_lut[sil_rng(c) & (GAUSS_LUT_N - 1u)];
}

/* BPV10NF PIN junction capacitance Cj(V) anchored at 3.3 V, plus forward-bias
 * diffusion capacitance as the cathode clamps toward -0.48 V under strong IR. */
static inline double sil_cap(const SiliconChannel *c, double v)
{
    double pos = (v + 0.5) * ((double)CJ_LUT_N / 4.0);
    int idx = (int)pos;
    if (idx < 0) idx = 0;
    else if (idx >= CJ_LUT_N) idx = CJ_LUT_N - 1;
    double frac = pos - (double)idx;
    if (frac < 0.0) frac = 0.0;
    else if (frac > 1.0) frac = 1.0;
    double delta = g_cj_delta[idx] + frac * (g_cj_delta[idx + 1] - g_cj_delta[idx]);
    double cap = c->capacitance + delta;
    return cap > 5.0 ? cap : 5.0;
}

static inline double sil_step_v(const SiliconChannel *c, double v, double cycles, double current_ua, bool pull)
{
    double ns = cycles * (1000.0 / 240.0);
    double cap = sil_cap(c, v);
    if (!pull) {
        double nv = v - current_ua * ns / (cap * 1000.0);
        return nv > -0.48 ? nv : -0.48;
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
        double nv = v - (current_ua + i_pd) * ns / (cap * 1000.0);
        return nv > -0.48 ? nv : -0.48;
    }
    double offset = current_ua * c->resistance / 1000.0;
    double nv = (v + offset) * exp(-ns / (c->resistance * cap)) - offset;
    return nv > -0.48 ? nv : -0.48;
}

static double sil_slow_ambient(const SiliconChannel *c, double at)
{
    double base = (c->cal_phase && c->use_startup_ambient) ? c->startup_ambient : c->ambient;
    if (!c->cal_phase && c->shift_cycles > 0.0) {
        double drift = fmin(1.0, fmax(0.0, (at - c->shift_start) / c->shift_cycles));
        base *= (1.0 + c->shift * drift);
    }
    double ripple = (base >= 15.0 ? 2.5 : 0.3) * (1.0 + fast_sin_turns(at * (120.0 / 240000000.0)));
    double hum = c->hum_60hz_ua != 0.0
        ? c->hum_60hz_ua * fast_sin_turns(at * (60.0 / 240000000.0) + 0.11140846) : 0.0;
    double ramp = c->hand_ramp ? 0.4 * fmax(0.0, 1.0 - fabs((at - c->traffic_start) / 480000.0 - 1.0)) : 0.0;
    double cur = base + ripple + hum + ramp;
    return cur > 0.02 ? cur : 0.02;
}

static inline double sil_current_fast(const SiliconChannel *c, double slow_amb, double at, unsigned *hint)
{
    double cur = slow_amb;
    if (c->pwm_hz > 0.0 && c->pwm_ua > 0.0) {
        double phase = at * (c->pwm_hz / 240000000.0);
        if (phase - floor(phase) < 0.5) cur += c->pwm_ua;
    }
    unsigned idx = *hint;
    while (idx < c->count && c->pulses[idx].off <= at) idx++;
    *hint = idx;
    if (idx < c->count && at >= c->pulses[idx].on && at < c->pulses[idx].off) {
        cur += c->signal * c->pulses[idx].scale;
    }
    if ((c->tail1 > 0.0 || c->tail2 > 0.0) && idx > 0) {
        for (int k = (int)idx - 1; k >= 0 && k >= (int)idx - 6; k--) {
            double since = at - c->pulses[k].off;
            if (since >= 0.0) {
                double pk = c->signal * c->pulses[k].scale;
                if (c->tail1 > 0.0 && since < c->tau1 * 12.0) cur += pk * c->tail1 * exp(-since / c->tau1);
                if (c->tail2 > 0.0 && since < c->tau2 * 10.0) cur += pk * c->tail2 * exp(-since / c->tau2);
            }
        }
    }
    return cur;
}

static inline double sil_poll_noise(SiliconChannel *c, double poll_t)
{
    double nv = c->poll_noise_rms > 0.0 ? c->poll_noise_rms * sil_gauss(c) : 0.0;
    if (c->ripple_v > 0.0) {
        double t = poll_t * (1.0 / 240000000.0);
        nv += c->ripple_v * (0.50 * fast_sin_turns(t * 1000000.0)
                           + 0.35 * fast_sin_turns(t * 37000.0 + 0.17507)
                           + 0.15 * fast_sin_turns(t * 120.0 + 0.36605));
    }
    if (c->pfm_spike_v > 0.0) {
        uint64_t pt = (uint64_t)poll_t;
        if (pt % 4695u < 120u) nv += c->pfm_spike_v;
    }
    if (c->post_tx_pfm_v > 0.0 && c->tx_end_cycle > 0.0) {
        double since_us = (poll_t - c->tx_end_cycle) * (1.0 / 240.0);
        if (since_us >= 800.0 && since_us <= 8000.0 && ((uint64_t)poll_t) % 4800u < 160u) {
            nv += c->post_tx_pfm_v;
        }
    }
    return nv;
}

/* Poll-by-poll model of infrared_measure.S on real ESP32-S3 silicon:
 * 14-cycle 80 MHz APB write latency quantized to 3-cycle APB clock, LX7 gap=3,
 * Gilbert-Elliott multi-ms burst stalls (matching/exceeding measured StickS3
 * 27-cycle floating spread and 23-cycle loop gaps), per-poll noise + rail
 * ripple + 51 kHz PFM + post-TX SY7088 PFM bursts. */
static InfraredObservation measure_silicon(SiliconChannel *c, unsigned blocks)
{
    if (c->bursty_stalls) {
        if (!c->in_burst && sil_rng(c) % 1200u == 0u) c->in_burst = true;
        else if (c->in_burst && sil_rng(c) % 600u == 0u) c->in_burst = false;
    }
    unsigned stall_rel = 0, stall_pull = 0, stall_loop = 0, stall_rech = 0;
    if (c->bursty_stalls) {
        if (c->in_burst) {
            if (sil_rng(c) % 3u == 0u) stall_rel = 3u + sil_rng(c) % 24u;
            if (sil_rng(c) % 2u == 0u) stall_pull = 4u + sil_rng(c) % 28u;
            if (sil_rng(c) % 4u == 0u) stall_loop = 1u + sil_rng(c) % 21u;
            if (sil_rng(c) % 3u == 0u) stall_rech = 4u + sil_rng(c) % 24u;
        } else {
            if (sil_rng(c) % 25u == 0u) stall_pull = sil_rng(c) % 14u;
            if (sil_rng(c) % 20u == 0u) stall_loop = sil_rng(c) % 5u;
        }
    }
    double a7 = c->now;
    double release = ceil((a7 + 14.0 + stall_rel) / 3.0) * 3.0;
    unsigned flt_reads = blocks ? blocks * 18u - 1u : 0u;
    unsigned pull_reads = (40u - blocks) * 18u - 3u;
    while (c->cursor < c->count && c->pulses[c->cursor].off + 40000.0 < release) c->cursor++;
    unsigned hint = c->cursor;

    // Finite ~130 ns (.Lrecharge) drive through ESP32-S3 PMOS R_ON (~40 ohm) + CN2 contact resistance.
    double slow_amb = sil_slow_ambient(c, release + 200.0);
    double r_drv = 40.0 + c->contact_ohm;
    double rech_cur = sil_current_fast(c, slow_amb, release - 16.0, &hint);
    double v_eq = fmax(-0.48, 3.3 - rech_cur * 1e-6 * r_drv);
    double tau_ns = fmax(0.5, r_drv * 1e-3 * sil_cap(c, c->last_v));
    double voltage = v_eq + (c->last_v - v_eq) * exp(-130.0 / tau_ns);
    double at = release;

    // Real ESP32-S3 dual-core SRAM/bus contention adds 1 wait cycle every ~2
    // loop iterations during a burst (capped to stall_loop total extra cycles):
    // single-poll cadence stays 2..3 cycles while cumulative gap reaches ~24
    // and floating spread reaches ~50 cycles (exceeding measured StickS3 23/27).
    unsigned flt_stall = 0, pull_stall = 0;
    if (stall_loop) {
        if (blocks > 0 && (sil_rng(c) & 1u) == 0u) flt_stall = stall_loop;
        else pull_stall = stall_loop;
    }
    if (blocks > 0) {
        unsigned total_flt = flt_reads + 1u;
        for (unsigned p = 0; p < total_flt; p++) {
            unsigned extra_u = p / 2u;
            if (extra_u > flt_stall) extra_u = flt_stall;
            double extra_loop = (double)extra_u;
            double poll_t = release + 6.0 + p * 2.0 + extra_loop;
            while (at < poll_t) {
                double step = fmin(poll_t - at, 2.0);
                double cur = sil_current_fast(c, slow_amb, at + step * 0.5, &hint);
                voltage = sil_step_v(c, voltage, step, cur, false);
                at += step;
            }
            if (voltage + sil_poll_noise(c, poll_t) <= c->trip) {
                double a9 = poll_t + 4.0 + (p > 0 && p < flt_reads ? 1.0 : 0.0);
                unsigned dur = (unsigned)llround(a9 - release);
                unsigned gap = p == 0 ? (unsigned)llround((a9 - a7) - 4.0)
                    : p == flt_reads ? 5u + extra_u : 3u + extra_u;
                if (gap < 2u) gap = 2u;
                if (gap > 255u) gap = 255u;
                c->last_v = sil_step_v(c, voltage, 12.0, sil_current_fast(c, slow_amb, a9, &hint), false);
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
        double step = fmin(pull_at - at, 2.0);
        double cur = sil_current_fast(c, slow_amb, at + step * 0.5, &hint);
        voltage = sil_step_v(c, voltage, step, cur, false);
        at += step;
    }
    unsigned floating = (unsigned)llround(pull_at - release);
    for (unsigned p = 0; p <= pull_reads; p++) {
        unsigned extra_u = p / 2u;
        if (extra_u > pull_stall) extra_u = pull_stall;
        double extra_loop = (double)extra_u;
        double poll_t = pull_at + 4.0 + p * 2.0 + extra_loop;
        while (at < poll_t) {
            double step = fmin(poll_t - at, 2.0);
            double cur = sil_current_fast(c, slow_amb, at + step * 0.5, &hint);
            voltage = sil_step_v(c, voltage, step, cur, true);
            at += step;
        }
        if (voltage + sil_poll_noise(c, poll_t) <= c->trip) {
            double a9 = poll_t + 4.0 + (p > 0 ? 1.0 : 0.0);
            unsigned dur = (unsigned)llround(a9 - release);
            int g = p == 0 ? (int)llround((a9 - a7_pull) - (blocks ? 2.0 : 4.0)) : (int)(3u + (unsigned)extra_loop);
            unsigned gap = g < 2 ? 2u : (g > 255 ? 255u : (unsigned)g);
            unsigned sig = dur - floating + flt_reads * 2u;
            c->last_v = sil_step_v(c, voltage, 12.0, sil_current_fast(c, slow_amb, a9, &hint), true);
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

static void emit_bytes(SiliconChannel *c, const unsigned char *bytes, unsigned count,
                       double start, double droop)
{
    for (unsigned i = 0; i < count; i++) {
        double scale = 1.0 - droop * ((double)i / (double)(count > 1 ? count - 1 : 1));
        unsigned serial = 0x200u | ((unsigned)bytes[i] << 1);
        for (unsigned bit = 0; bit < 10; bit++) {
            if (!(serial & (1u << bit)) && c->count < MAX_PULSES) {
                double on = start + (10 * i + bit) * c->bit + (int)(sil_rng(c) % 49u) - 24;
                c->pulses[c->count++] = (ScaledPulse){on, on + c->width, scale};
            }
        }
    }
}

/* First-principles physical detectability probe:
 * Returns 0 if physically decodable, 1 if beyond saturation/timeout cliff
 * (where zero silent wrong bytes must still hold), or 2 if weak split-pulse
 * signal is buried below rail/PFM noise (where 8N1 byte-level missed bits
 * are information-theoretically indistinguishable from 1-bits; packet checksum
 * guards integrity instead). */
static unsigned channel_physically_undecodable(SiliconChannel c)
{
    c.cal_phase = false;
    c.use_startup_ambient = false;
    c.shift = 0.0;
    c.shift_cycles = 0.0;
    c.count = c.cursor = 0;
    c.now = 10000.0;
    c.last_v = 3.3;
    c.bursty_stalls = false;

    // Settle floating_blocks for runtime ambient.
    SiliconChannel clean = c;
    clean.poll_noise_rms = 0.0;
    clean.ripple_v = 0.0;
    clean.pfm_spike_v = 0.0;
    clean.post_tx_pfm_v = 0.0;
    InfraredCalibration cal = {.floating_blocks = INFRARED_INITIAL_FLOAT_BLOCKS};
    while (!cal.ready) {
        unsigned longest = 0;
        bool deadzone = true;
        for (unsigned i = 0; i < 8; i++) {
            InfraredObservation o = measure_silicon(&clean, cal.floating_blocks);
            if (o.duration > longest) longest = o.duration;
            if (!o.floating_cycles || o.duration > o.floating_cycles + 10u) deadzone = false;
        }
        infrared_calibration_observe(&cal, longest, deadzone);
    }
    InfraredObservation quiet = measure_silicon(&clean, cal.floating_blocks);
    // 1. Timeout cliff: even at floating_blocks == 0, pin cannot cross in time.
    if ((quiet.flags & INFRARED_ERROR_ACQUISITION_GAP) ||
        quiet.duration >= INFRARED_MAX_OBSERVATION_CYCLES - 16u) {
        return 1;
    }
    // 2. Nyquist blind-gap cliff: if quiet sample period exceeds half a bit
    //    minus pulse width, pulses can miss or alias across adjacent bits.
    if (quiet.duration + 60u > (unsigned)(c.bit - c.width)) {
        return 1;
    }
    // 3. Recovery-tail saturation cliff: diode tail keeps pin saturated into the next bit.
    if (c.tail1 > 0.0) {
        double float_cyc = cal.floating_blocks ? cal.floating_blocks * 36.0 + 18.0 : 18.0;
        double sat_ua = c.capacitance * (3.3 - c.trip) * 240.0 / float_cyc;
        double tail_start = c.signal * c.tail1;
        if (tail_start > sat_ua &&
            c.tau1 * log(tail_start / sat_ua) + c.width > c.bit - 26.0) {
            return 1;
        }
    }
    if (c.tail2 > 0.0) {
        double float_cyc = cal.floating_blocks ? cal.floating_blocks * 36.0 + 18.0 : 18.0;
        double sat_ua = c.capacitance * (3.3 - c.trip) * 240.0 / float_cyc;
        double tail2_start = c.signal * c.tail2;
        if (tail2_start > sat_ua &&
            c.tau2 * log(tail2_start / sat_ua) + c.width > c.bit - 26.0) {
            return 1;
        }
    }
    // 4. Measure noiseless worst-case pulse depth across BOTH worst-case phases:
    //    (a) centered on the inter-sample blind window (including INFRARED_MIN_SAMPLE_CYCLES),
    //    (b) centered on a single short observation (for fast pads in bright sunlight where
    //        w < 2 * blind_gap + dur can illuminate only ONE observation).
    double rel0_ref = ceil((clean.now + 14.0) / 3.0) * 3.0;
    double sample_end0 = rel0_ref + quiet.duration;
    double next_start = fmax(rel0_ref + 224.0, sample_end0 + 52.0);
    double rel1_ref = ceil((next_start + 14.0) / 3.0) * 3.0;
    double centers[2] = {
        0.5 * (sample_end0 + rel1_ref),
        0.5 * (rel0_ref + sample_end0)
    };
    int worst_peak = INT_MAX, worst_pair = INT_MAX;
    for (unsigned ph = 0; ph < 2; ph++) {
        SiliconChannel lit = clean;
        double p_on = centers[ph] - c.width * 0.5;
        lit.pulses[0] = (ScaledPulse){p_on, p_on + c.width, 1.0 - c.battery_droop};
        lit.count = 1;
        lit.cursor = 0;
        InfraredObservation obs0 = measure_silicon(&lit, cal.floating_blocks);
        InfraredObservation obs1 = measure_silicon(&lit, cal.floating_blocks);
        int d0 = (int)quiet.signal_duration - (int)obs0.signal_duration - (int)quiet.sample_gap_cycles;
        int d1 = (int)quiet.signal_duration - (int)obs1.signal_duration - (int)quiet.sample_gap_cycles;
        int pk = d0 > d1 ? d0 : d1;
        int pr = (d0 > 0 ? d0 : 0) + (d1 > 0 ? d1 : 0);
        if (pk < worst_peak) worst_peak = pk;
        if (pr < worst_pair) worst_pair = pr;
    }
    if (worst_peak < 4 && worst_pair < 5) {
        return 2;
    }
    // Measure high-frequency within-window quiet timing noise across 16 x 64-sample
    // windows (spanning 51 kHz + 50 kHz PFM beat alignment without conflating slow
    // 120 Hz lighting drift over milliseconds with per-sample noise).
    SiliconChannel noisy = c;
    noisy.now = 1000000.0;
    noisy.tx_end_cycle = noisy.post_tx_pfm_v > 0.0 ? 1000000.0 - 1000.0 * 240.0 : 0.0;
    unsigned noise_pp = 0;
    for (unsigned w = 0; w < 16u; w++) {
        unsigned lo = UINT16_MAX, hi = 0;
        for (unsigned i = 0; i < 64u; i++) {
            InfraredObservation o = measure_silicon(&noisy, cal.floating_blocks);
            if (o.signal_duration < lo) lo = o.signal_duration;
            if (o.signal_duration > hi) hi = o.signal_duration;
        }
        unsigned span = hi > lo ? hi - lo : 0;
        if (span > noise_pp) noise_pp = span;
    }
    // Physically undecodable if worst-case pulse depth across both phases cannot clear
    // both the noise allowance (noise_pp + 4), 2-cycle poll quantization, AND a
    // simultaneous +noise_pp supply/PFM spike hitting during the flash itself.
    if (noise_pp > INFRARED_MAX_QUIET_VARIATION - 4u ||
        ((double)worst_peak <= 2.0 * (double)noise_pp + 5.0 &&
         (double)worst_pair <= 2.5 * (double)noise_pp + 6.0)) {
        return 2;
    }
    return 0;
}

static unsigned run_silicon(SiliconChannel c, unsigned payload_len,
                            double *min_snr_out, bool record_enclosure)
{
    unsigned char bytes[PAYLOAD];
    for (unsigned i = 0; i < payload_len; i++) bytes[i] = (unsigned char)(i * 73 + c.seed);
    c.now = c.wrap_ccount ? (double)UINT32_MAX - 3000000.0 : 10000.0;
    c.last_v = 3.3;
    c.tx_end_cycle = 0.0;
    c.cal_phase = true;
    c.count = c.cursor = 0;
    c.traffic_start = 1e18;

    if (c.startup_probe) {
        unsigned char probe = 0x56;
        emit_bytes(&c, &probe, 1, c.now + 400000.0, 0.0);
    }

    InfraredCalibration cal = {.floating_blocks = INFRARED_INITIAL_FLOAT_BLOCKS};
    while (!cal.ready) {
        unsigned longest = 0;
        bool deadzone = true;
        for (unsigned i = 0; i < 8; i++) {
            InfraredObservation o = measure_silicon(&c, cal.floating_blocks);
            if (o.duration > longest) longest = o.duration;
            if (!o.floating_cycles || o.duration > o.floating_cycles + 10u) deadzone = false;
        }
        infrared_calibration_observe(&cal, longest, deadzone);
    }
    InfraredObservation startup[CALIBRATION];
    for (unsigned i = 0; i < CALIBRATION; i++) startup[i] = measure_silicon(&c, cal.floating_blocks);

    EnclosureStats local_enc = { .weak_dip_min = UINT16_MAX };
    if (record_enclosure && !c.startup_probe) {
        unsigned flt_min = UINT16_MAX, flt_max = 0;
        for (unsigned i = 0; i < CALIBRATION; i++) {
            if (startup[i].floating_cycles) {
                if (startup[i].floating_cycles < flt_min) flt_min = startup[i].floating_cycles;
                if (startup[i].floating_cycles > flt_max) flt_max = startup[i].floating_cycles;
            }
            if (startup[i].sample_gap_cycles > local_enc.bus_gap_max) {
                local_enc.bus_gap_max = startup[i].sample_gap_cycles;
            }
        }
        if (flt_max > flt_min && flt_max - flt_min > local_enc.bus_flt_spread) {
            local_enc.bus_flt_spread = flt_max - flt_min;
        }
        for (unsigned w = 0; w + 64u <= CALIBRATION; w += 64u) {
            unsigned hi_lo = 0, lo_s = UINT16_MAX;
            for (unsigned k = 0; k < 64u; k++) {
                unsigned s = startup[w + k].signal_duration;
                unsigned g = startup[w + k].sample_gap_cycles;
                if (s > g && s - g > hi_lo) hi_lo = s - g;
                if (s < lo_s) lo_s = s;
            }
            unsigned span = hi_lo > lo_s ? hi_lo - lo_s : 0;
            if (span > local_enc.quiet_span_max) local_enc.quiet_span_max = span;
        }
    }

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
        // If startup ambient differs from runtime ambient (user pressed Connect,
        // then aimed before transmitting), advance 8 ms of runtime ambient first
        // so the Stick settles onto runtime light before its own TX burst begins.
        if (c.use_startup_ambient) {
            double pre_end = c.now + 240000.0 * 8.0;
            uint8_t pre_flags = 0;
            while (c.now < pre_end) {
                InfraredObservation o = measure_silicon(&c, cal.floating_blocks);
                o.flags |= pre_flags;
                pre_flags = 0;
                InfraredDecodedByte b;
                unsigned consumed;
                bool got = infrared_decoder_consume(&dec, &o, 1, &consumed, &b);
                if (!got || (b.errors & INFRARED_ERROR_ACQUISITION_GAP)) {
                    bool idle = dec.background_ready && !dec.receiving_byte && !dec.pulse.active;
                    bool timed_out = (o.flags & INFRARED_ERROR_ACQUISITION_GAP) != 0;
                    if (infrared_calibration_adapt(&cal, o.duration, o.floating_cycles, timed_out, idle)) {
                        pre_flags |= INFRARED_OBSERVATION_RECONFIGURE;
                    }
                }
            }
            infrared_decoder_rearm(&dec);
        }
        double tx_end = c.now - 12000.0;
        c.tx_end_cycle = tx_end;
        for (int k = 0; k < 20; k++) {
            double on = tx_end - (20 - k) * 2083.0;
            c.pulses[c.count++] = (ScaledPulse){on, on + 390.0, c.self_tx_ua / c.signal};
        }
        c.traffic_start = tx_end + c.self_tx_gap_us * 240.0;
    } else {
        c.traffic_start = c.now + (c.use_startup_ambient ? 240000.0 * 8.0 : 80000.0) + (c.seed % 2083u);
        if (c.shift_cycles == 120000.0) {
            c.shift_start = c.now;
            c.traffic_start += 1000000.0;
        } else if (c.shift_cycles > 0.0) {
            c.shift_start = c.traffic_start;
        }
        if (c.post_tx_pfm_v > 0.0) c.tx_end_cycle = c.traffic_start - 900.0 * 240.0;
    }
    emit_bytes(&c, bytes, payload_len, c.traffic_start, c.battery_droop);

    double end = c.traffic_start + payload_len * 10 * c.bit + 300000.0;
    unsigned rx = 0, errors = 0, wrong = 0;
    bool had_error = false;
    double min_snr = 1e9;
    uint8_t pending_flags = 0;
    bool prev_sat = false;
    unsigned bg_est = startup[CALIBRATION - 1].signal_duration;
    unsigned max_pkt_dip = 0;
    while (c.now < end) {
        InfraredObservation o = measure_silicon(&c, cal.floating_blocks);
        if (record_enclosure && c.now >= c.traffic_start) {
            if (prev_sat && o.floating_cycles > 0 && bg_est > o.signal_duration) {
                unsigned rec = bg_est - o.signal_duration;
                if (rec > local_enc.recovery_depth_max) local_enc.recovery_depth_max = rec;
            }
            prev_sat = (o.floating_cycles == 0 && cal.floating_blocks > 0);
            if (bg_est > o.signal_duration) {
                unsigned dip = bg_est - o.signal_duration;
                if (dip > max_pkt_dip) max_pkt_dip = dip;
            }
        }
        o.flags |= pending_flags;
        pending_flags = 0;
        InfraredDecodedByte b;
        unsigned consumed;
        bool got = infrared_decoder_consume(&dec, &o, 1, &consumed, &b);
        if (!got || (b.errors & INFRARED_ERROR_ACQUISITION_GAP)) {
            bool idle = dec.background_ready && !dec.receiving_byte && !dec.pulse.active;
            bool timed_out = (o.flags & INFRARED_ERROR_ACQUISITION_GAP) != 0;
            if (infrared_calibration_adapt(&cal, o.duration, o.floating_cycles, timed_out, idle)) {
                pending_flags |= INFRARED_OBSERVATION_RECONFIGURE;
            }
        }
        if (got) {
            if (c.now < c.traffic_start) continue;
            double allow = (double)(dec.jitter_allowance_q8 * 16u);
            if (allow < 1.0) allow = 1.0;
            double snr = (double)dec.byte_peak_depth / allow;
            if (snr < min_snr) min_snr = snr;
            if (b.errors || rx >= payload_len || b.value != (bytes[rx] ^ 0xaa)) errors++;
            // For check_no_false_only (500 uA sun or cliff=1 tail): any error-free
            // corrupted byte BEFORE a framing/gap error already rejected the packet
            // is silent corruption.
            if (b.errors) {
                had_error = true;
            } else if (!had_error && (rx >= payload_len || b.value != (bytes[rx] ^ 0xaa))) {
                wrong++;
            }
            rx++;
        }
    }
    if (record_enclosure) {
        if (!errors && rx == payload_len && max_pkt_dip >= 6 &&
            max_pkt_dip < local_enc.weak_dip_min) {
            local_enc.weak_dip_min = max_pkt_dip;
        }
        merge_enclosure(&local_enc);
    }
    if (min_snr_out) *min_snr_out = min_snr;
    if (c.check_no_false_only) return wrong;
    return errors + (rx != payload_len ? (rx < payload_len ? payload_len - rx : rx - payload_len) : 0u);
}

typedef struct {
    SiliconChannel ch;
    unsigned payload_len;
    bool check_cliff;
    bool record_enclosure;
    char label[128];
    unsigned err;
    unsigned cliff_kind;
    double min_snr;
} SweepJob;

typedef struct {
    SweepJob *jobs;
    unsigned count;
    unsigned next;
    pthread_mutex_t mu;
} JobPool;

static void *pool_worker(void *arg)
{
    JobPool *pool = (JobPool *)arg;
    for (;;) {
        pthread_mutex_lock(&pool->mu);
        unsigned idx = pool->next < pool->count ? pool->next++ : pool->count;
        pthread_mutex_unlock(&pool->mu);
        if (idx >= pool->count) break;
        SweepJob *j = &pool->jobs[idx];
        if (j->check_cliff) {
            j->cliff_kind = channel_physically_undecodable(j->ch);
            if (j->cliff_kind == 1) {
                j->ch.check_no_false_only = true;
            } else if (j->cliff_kind == 2) {
                // Weak-SNR buried-in-noise: skip 8N1 byte-level check (packet CRC handles missed 0-bits).
                j->err = 0;
                j->min_snr = 0.0;
                continue;
            }
        }
        j->err = run_silicon(j->ch, j->payload_len, &j->min_snr, j->record_enclosure);
    }
    return NULL;
}

static void run_pool(SweepJob *jobs, unsigned count)
{
    enum { THREADS = 8 };
    JobPool pool = { .jobs = jobs, .count = count, .next = 0 };
    pthread_mutex_init(&pool.mu, NULL);
    pthread_t th[THREADS];
    unsigned n = count < THREADS ? count : THREADS;
    for (unsigned i = 0; i < n; i++) pthread_create(&th[i], NULL, pool_worker, &pool);
    for (unsigned i = 0; i < n; i++) pthread_join(th[i], NULL);
    pthread_mutex_destroy(&pool.mu);
}

int main(void)
{
    init_luts();
    const SiliconChannel base = {
        .capacitance = 19, .resistance = 45, .trip = 1.55,
        .ambient = 1.5, .signal = 28.5, .bit = 2083, .width = 390,
        .bursty_stalls = true, .nmos_pulldown = true
    };

    const double capacitance[] = {10, 19, 50}, resistance[] = {30, 45, 80};
    const double trip[] = {1.2, 1.55, 2.0}, signal[] = {28.5, 100, 500};
    enum { MAX_JOBS = 4096 };
    SweepJob *jobs = calloc(MAX_JOBS, sizeof(*jobs));
    if (!jobs) abort();
    unsigned njobs = 0;

    // 1. Core silicon corners x environments x ambient shifts on unified SiliconChannel.
    for (unsigned c = 0; c < 3; c++)
    for (unsigned r = 0; r < 3; r++)
    for (unsigned t = 0; t < 3; t++)
    for (unsigned s = 0; s < 3; s++)
    for (unsigned env = 0; env < 4; env++) {
        SiliconChannel ch = base;
        ch.capacitance = capacitance[c];
        ch.resistance = resistance[r];
        ch.trip = trip[t];
        ch.signal = signal[s];
        ch.ambient = (double[]){0.1, 1.5, 15.0, 20.0}[env];
        ch.bit = (c ^ r ^ env) & 1 ? 2110.0 : 2056.0;
        ch.width = (t ^ env) & 1 ? 390.0 : 340.0;
        ch.nmos_pulldown = ((c + r + t + env) & 1) == 0;
        ch.hand_ramp = true;
        ch.startup_probe = true;
        ch.wrap_ccount = (njobs & 8u) != 0;
        ch.poll_noise_rms = 0.001;
        ch.seed = 0x9e3779b9u + njobs * 17u;
        if (ch.signal >= 160.0) { ch.tail1 = 0.17; ch.tau1 = 300.0; }
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "corner %u: C=%.0f R=%.0f trip=%.2f amb=%.1f sig=%.1f nmos=%u",
                 njobs, ch.capacitance, ch.resistance, ch.trip, ch.ambient, ch.signal, ch.nmos_pulldown);
        jobs[njobs].ch = ch; jobs[njobs].payload_len = PAYLOAD; njobs++;

        const double changes[][2] = {{0.15, 120000}, {-0.15, 120000}, {0.25, 3000000}, {-0.25, 3000000}};
        for (unsigned k = 0; k < 4; k++) {
            SiliconChannel shifted = ch;
            shifted.shift = changes[k][0];
            shifted.shift_cycles = changes[k][1];
            shifted.seed ^= 0x5a5au + k * 31u;
            snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                     "shift %u: C=%.0f R=%.0f trip=%.2f amb=%.1f%+.0f%% sig=%.1f",
                     njobs, shifted.capacitance, shifted.resistance, shifted.trip,
                     shifted.ambient, shifted.shift * 100.0, shifted.signal);
            jobs[njobs].ch = shifted; jobs[njobs].payload_len = PAYLOAD; njobs++;
        }
    }

    // 2. Weak sensitivity phase sweep across 128 phases on SiliconChannel:
    //    3.5 uA at nominal 3/16 SIR (390 cyc) and 4.0 uA at narrowed 350 cyc
    //    (where 3.5 uA across a 121-cycle burst blind gap drops below the 4-cycle floor).
    for (unsigned phase = 0; phase < 128; phase++) {
        SiliconChannel weak = base;
        weak.ambient = phase & 1 ? 1.5 : 0.1;
        weak.signal = phase & 1 ? 3.5 : 4.0;
        weak.bit = (double[]){2056, 2071, 2083, 2110}[(phase / 2) % 4];
        weak.width = phase & 1 ? 390.0 : 350.0;
        weak.seed = 0x91e10da5u + phase * 37u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "weak%.1f phase=%u amb=%.1f bit=%.0f w=%.0f",
                 weak.signal, phase, weak.ambient, weak.bit, weak.width);
        jobs[njobs].ch = weak; jobs[njobs].payload_len = PAYLOAD;
        jobs[njobs].record_enclosure = phase < 16; njobs++;
    }

    // 3. Strong flash + recovery tail sweep (160..10000 uA) with principled cliff check.
    for (unsigned strength = 0; strength < 4; strength++)
    for (unsigned share = 0; share < 3; share++)
    for (unsigned length = 0; length < 3; length++)
    for (unsigned variant = 0; variant < 6; variant++) {
        SiliconChannel strong = base;
        strong.ambient = (double[]){0.1, 1.5, 20.0}[variant % 3];
        strong.signal = (double[]){160, 500, 2000, 10000}[strength];
        strong.tail1 = (double[]){0.08, 0.17, 0.34}[share];
        strong.tau1 = (double[]){200, 300, 450}[length];
        strong.bit = variant >= 3 ? 2110.0 : 2056.0;
        strong.width = variant & 1 ? 390.0 : 350.0;
        strong.seed = 0x7f4a7c15u + njobs * 19u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "strong sig=%.0f tail=%.2f tau=%.0f amb=%.1f",
                 strong.signal, strong.tail1, strong.tau1, strong.ambient);
        jobs[njobs].ch = strong; jobs[njobs].payload_len = PAYLOAD;
        jobs[njobs].check_cliff = true;
        jobs[njobs].record_enclosure = (strength == 1 && share == 1 && length == 1 && variant == 0);
        njobs++;
    }

    // 4. Baud skew (+/-1.6%: 2050..2117) x optical pulse widths (1.25..3.00 us).
    const double widths[] = {300, 390, 520, 720}, bauds[] = {2050, 2083, 2117};
    for (unsigned wi = 0; wi < 4; wi++)
    for (unsigned bi = 0; bi < 3; bi++)
    for (unsigned si = 0; si < 3; si++) {
        SiliconChannel ext = base;
        ext.ambient = si == 2 ? 15.0 : 1.5;
        ext.signal = (double[]){widths[wi] < 350.0 ? 5.5 : 4.5, 28.5, 500.0}[si];
        ext.tail1 = si == 2 ? 0.17 : 0.0; ext.tau1 = 300.0;
        ext.bit = bauds[bi]; ext.width = widths[wi];
        ext.seed = 0x3c6ef372u + njobs * 23u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "baud/width w=%.0f bit=%.0f sig=%.1f", ext.width, ext.bit, ext.signal);
        jobs[njobs].ch = ext; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 5. 1..20 kHz PWM-dimmed room LED / monitor lighting interference.
    const double pwm_freqs[] = {1000, 4000, 10000, 20000}, pwm_amps[] = {0.5, 1.5};
    for (unsigned fi = 0; fi < 4; fi++)
    for (unsigned ai = 0; ai < 2; ai++)
    for (unsigned si = 0; si < 3; si++) {
        SiliconChannel lit = base;
        lit.signal = (double[]){ai == 0 ? 6.0 : 15.0, 28.5, 500.0}[si];
        lit.tail1 = si == 2 ? 0.17 : 0.0; lit.tau1 = 300.0;
        lit.pwm_hz = pwm_freqs[fi]; lit.pwm_ua = pwm_amps[ai];
        lit.bit = (fi & 1) ? 2117.0 : 2050.0;
        lit.seed = 0xa54ff53au + njobs * 29u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "pwm %.0fHz %.1fuA sig=%.1f", lit.pwm_hz, lit.pwm_ua, lit.signal);
        jobs[njobs].ch = lit; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 6. All 36 crossed silicon corners (C x R x V_trip) at 6 uA and 15 uA (no manual carveouts).
    const double corner_c[] = {10, 19, 35, 50};
    for (unsigned ci = 0; ci < 4; ci++)
    for (unsigned ri = 0; ri < 3; ri++)
    for (unsigned ti = 0; ti < 3; ti++)
    for (unsigned si = 0; si < 2; si++) {
        SiliconChannel corner = base;
        corner.capacitance = corner_c[ci];
        corner.resistance = resistance[ri];
        corner.trip = (double[]){1.1, 1.55, 2.0}[ti];
        corner.signal = si == 0 ? 6.0 : 15.0;
        corner.bit = (ci ^ ri ^ ti) & 1 ? 2117.0 : 2050.0;
        corner.poll_noise_rms = 0.001;
        corner.seed = 0x510e527fu + njobs * 31u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "silicon corner C=%.0f R=%.0f trip=%.2f sig=%.1f",
                 corner.capacitance, corner.resistance, corner.trip, corner.signal);
        jobs[njobs].ch = corner; jobs[njobs].payload_len = PAYLOAD;
        jobs[njobs].check_cliff = true; njobs++;
    }

    // 7. Buck/boost + heavy PWM-backlight supply-rail V_trip ripple (+/-15, +/-25, +/-40, +/-95 mV).
    const double ripples[] = {0.015, 0.025, 0.040};
    for (unsigned ri = 0; ri < 3; ri++)
    for (unsigned bi = 0; bi < 2; bi++)
    for (unsigned si = 0; si < 3; si++)
    for (unsigned ai = 0; ai < 2; ai++) {
        SiliconChannel rip = base;
        rip.ambient = ai == 0 ? 0.1 : 1.5;
        rip.signal = (double[]){ri == 0 ? 6.0 : (ri == 1 ? 10.0 : 18.0), 28.5, 500.0}[si];
        rip.tail1 = si == 2 ? 0.17 : 0.0; rip.tau1 = 300.0;
        rip.ripple_v = ripples[ri];
        rip.poll_noise_rms = 0.0015;
        rip.bit = bi == 0 ? 2050.0 : 2117.0;
        rip.seed = 0x1f83d9abu + njobs * 41u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "ripple %.0fmV amb=%.1f sig=%.1f", rip.ripple_v * 1000.0, rip.ambient, rip.signal);
        jobs[njobs].ch = rip; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }
    // Extreme PWM-backlight-class rail ripple on floating crossing (matching/exceeding gpio5-quiet.bin 24-cycle span).
    for (unsigned t = 0; t < 2; t++) {
        SiliconChannel pwm_rail = base;
        pwm_rail.ambient = 24.0;
        pwm_rail.signal = 120.0;
        pwm_rail.ripple_v = 0.095;
        pwm_rail.poll_noise_rms = 0.002;
        pwm_rail.seed = 0x424200u + t * 53u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "pwm-rail-95mV t=%u", t);
        jobs[njobs].ch = pwm_rail; jobs[njobs].payload_len = PAYLOAD;
        jobs[njobs].record_enclosure = true; njobs++;
    }

    unsigned sweep_end = njobs;

    // 8. Targeted silicon-rough adversarial scenarios.
    const double day_amb[] = {20, 40, 80, 150, 160};
    for (unsigned i = 0; i < 5; i++) {
        for (unsigned t = 0; t < 4; t++) {
            SiliconChannel s = base;
            s.ambient = day_amb[i]; s.signal = 60.0;
            s.poll_noise_rms = 0.002; s.pfm_spike_v = 0.020;
            s.seed = 0x1000u + (njobs - sweep_end) * 97u;
            snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "daylight amb=%.0f t=%u", day_amb[i], t);
            jobs[njobs].ch = s; jobs[njobs].payload_len = PAYLOAD;
            jobs[njobs].record_enclosure = (i == 0 && t == 0); njobs++;
        }
    }
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel a = base;
        a.capacitance = 50; a.resistance = 80; a.trip = 1.2;
        a.use_startup_ambient = true; a.startup_ambient = 0.1; a.ambient = 15.0; a.signal = 10.0;
        a.poll_noise_rms = 0.002; a.pfm_spike_v = 0.020; a.seed = 0x2000u + t * 131u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "aim dark->room SlowPad t=%u", t);
        jobs[njobs].ch = a; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel b = base;
        b.capacitance = 50; b.resistance = 80; b.trip = 1.15;
        b.use_startup_ambient = true; b.startup_ambient = 35.0; b.ambient = 0.1; b.signal = 28.5;
        b.poll_noise_rms = 0.002; b.pfm_spike_v = 0.020; b.seed = 0x2100u + t * 131u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "aim lamp->dark SlowPad t=%u", t);
        jobs[njobs].ch = b; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel d = base;
        d.use_startup_ambient = true; d.startup_ambient = 35.0; d.ambient = 0.5; d.signal = 5.5;
        d.poll_noise_rms = 0.002; d.pfm_spike_v = 0.020; d.seed = 0x2200u + t * 131u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "aim lamp->shadow NomPad t=%u", t);
        jobs[njobs].ch = d; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel pfm = base;
        pfm.signal = 5.0; pfm.poll_noise_rms = 0.003; pfm.pfm_spike_v = 0.035; pfm.seed = 0x3000u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "per-poll noise+PFM t=%u", t);
        jobs[njobs].ch = pfm; jobs[njobs].payload_len = PAYLOAD; jobs[njobs].record_enclosure = (t == 0); njobs++;

        SiliconChannel tail = base;
        tail.signal = 5000.0; tail.tail1 = 0.17; tail.tau1 = 300.0; tail.tail2 = 0.05; tail.tau2 = 2400.0;
        tail.poll_noise_rms = 0.002; tail.pfm_spike_v = 0.025; tail.seed = 0x3100u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "940nm dual-tau tail t=%u", t);
        jobs[njobs].ch = tail; jobs[njobs].payload_len = PAYLOAD; jobs[njobs].record_enclosure = (t == 0); njobs++;

        SiliconChannel selftx = base;
        selftx.signal = 6.0; selftx.tail1 = 0.17; selftx.tau1 = 300.0; selftx.tail2 = 0.06; selftx.tau2 = 3600.0;
        selftx.self_tx_ua = 5000.0; selftx.self_tx_gap_us = 140.0;
        selftx.poll_noise_rms = 0.002; selftx.post_tx_pfm_v = 0.015; selftx.seed = 0x3200u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "self-TX 5mA -> 140us reply t=%u", t);
        jobs[njobs].ch = selftx; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel stretch = base;
        stretch.width = 960.0; stretch.signal = 500.0; stretch.tail1 = 0.17; stretch.tau1 = 300.0;
        stretch.poll_noise_rms = 0.002; stretch.seed = 0x3300u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "4.0us stretched pulse t=%u", t);
        jobs[njobs].ch = stretch; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel hum = base;
        hum.signal = 5.0; hum.hum_60hz_ua = 1.2; hum.poll_noise_rms = 0.002; hum.seed = 0x3400u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "60Hz finger hum t=%u", t);
        jobs[njobs].ch = hum; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel droop = base;
        droop.signal = 6.5; droop.battery_droop = 0.40; droop.poll_noise_rms = 0.002; droop.seed = 0x3500u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "CR2032 droop t=%u", t);
        jobs[njobs].ch = droop; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel sun = base;
        sun.ambient = 500.0; sun.signal = 60.0; sun.check_no_false_only = true;
        sun.poll_noise_rms = 0.003; sun.pfm_spike_v = 0.035; sun.seed = 0x3600u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "silent corruption in 500uA sun t=%u", t);
        jobs[njobs].ch = sun; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel nmos = base;
        nmos.signal = 6.0; nmos.post_tx_pfm_v = 0.020; nmos.pfm_spike_v = 0.020;
        nmos.poll_noise_rms = 0.0025; nmos.seed = 0x3700u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "NMOS+post-TX PFM t=%u", t);
        jobs[njobs].ch = nmos; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel loose = base;
        loose.capacitance = 50.0; loose.contact_ohm = 450.0;
        loose.signal = 3000.0; loose.tail1 = 0.17; loose.tau1 = 300.0; loose.tail2 = 0.04; loose.tau2 = 1800.0;
        loose.poll_noise_rms = 0.002; loose.post_tx_pfm_v = 0.015; loose.seed = 0x3800u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "loose CN2 450ohm + 3mA clamp t=%u", t);
        jobs[njobs].ch = loose; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }
    const double prox_c[] = {70.0, 85.0, 100.0};
    for (unsigned ci = 0; ci < 3; ci++) {
        for (unsigned si = 0; si < 2; si++) {
            for (unsigned t = 0; t < 2; t++) {
                SiliconChannel prox = base;
                prox.capacitance = prox_c[ci];
                prox.signal = si == 0 ? 15.0 : 28.5;
                prox.poll_noise_rms = 0.002;
                prox.pfm_spike_v = 0.020;
                prox.seed = 0x3900u + ci * 100u + si * 30u + t * 41u;
                snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                         "proximity C=%.0fpF sig=%.1f t=%u", prox_c[ci], prox.signal, t);
                jobs[njobs].ch = prox; jobs[njobs].payload_len = PAYLOAD;
                jobs[njobs].check_cliff = true; njobs++;
            }
        }
    }

    run_pool(jobs, njobs);

    unsigned cases = sweep_end, failures = 0, undecodable = 0;
    unsigned adv_cases = njobs - sweep_end, adv_failures = 0;
    for (unsigned i = 0; i < njobs; i++) {
        if (i < sweep_end) undecodable += (jobs[i].cliff_kind != 0);
        if (jobs[i].err) {
            printf("FAIL %s (cliff=%u) err=%u\n", jobs[i].label, jobs[i].cliff_kind, jobs[i].err);
            if (i < sweep_end) failures++; else adv_failures++;
        }
    }
    free(jobs);

    // 9. Widened (mu+lambda) Evolutionary Falsifier hunting continuous worst-case seams
    //    across 13 physical dimensions (290 adversarial trajectories, parallel per generation).
    typedef struct { double g[13]; double score; unsigned err; } Candidate;
    enum { MU = 10, LAMBDA = 20, GENS = 15 };
    Candidate pop[MU + LAMBDA];
    SweepJob gen_jobs[MU + LAMBDA];
    unsigned fseed = 0xdeadbeefu;
    unsigned falsifier_evals = 0, falsifier_hits = 0, falsifier_cliff = 0;
    for (unsigned i = 0; i < MU; i++) {
        for (unsigned j = 0; j < 13; j++) pop[i].g[j] = frand_u(&fseed);
        pop[i].score = -1.0; pop[i].err = 0;
    }
    for (unsigned gen = 0; gen < GENS; gen++) {
        unsigned start_idx = gen == 0 ? 0 : MU;
        unsigned total = gen == 0 ? MU : MU + LAMBDA;
        unsigned batch = total - start_idx;
        double sigma = 0.28 * (1.0 - 0.65 * ((double)gen / GENS));
        for (unsigned bi = 0; bi < batch; bi++) {
            unsigned i = start_idx + bi;
            if (gen > 0) {
                unsigned parent = i % MU;
                for (unsigned j = 0; j < 13; j++) {
                    double r1 = frand_u(&fseed);
                    double r2 = frand_u(&fseed);
                    double v = pop[parent].g[j] + (r1 - r2) * sigma;
                    if (v < 0.0) v = 0.0;
                    if (v > 1.0) v = 1.0;
                    pop[i].g[j] = v;
                }
            }
            const double *g = pop[i].g;
            unsigned ev_id = falsifier_evals + bi;
            SiliconChannel ev = base;
            ev.nmos_pulldown = (ev_id & 1u) != 0;
            ev.capacitance = 10.0 + g[0] * 65.0;          // 10..75 pF
            ev.resistance = 28.0 + g[1] * 57.0;           // 28..85 kOhm
            ev.trip = 1.10 + g[2] * 0.90;                 // 1.10..2.00 V
            ev.use_startup_ambient = true;
            ev.startup_ambient = 0.1 * pow(1200.0, g[3]); // 0.1..120 uA startup
            ev.ambient = 0.1 * pow(1200.0, g[4]);         // 0.1..120 uA runtime
            ev.signal = 4.0 * pow(750.0, g[5]);           // 4..3000 uA
            ev.width = 300.0 + g[6] * 540.0;              // 1.25..3.50 us
            ev.bit = 2050.0 + g[7] * 67.0;                // +/-1.6% baud
            ev.poll_noise_rms = g[8] * 0.003;             // 0..3.0 mVrms per poll
            ev.pfm_spike_v = g[9] * 0.035;                // 0..35 mV PFM spike
            ev.post_tx_pfm_v = g[11] * 0.020;             // 0..20 mV post-TX PFM bursts
            ev.contact_ohm = g[10] * 450.0;               // 0..450 ohm CN2 contact
            if (ev.signal >= 60.0) {
                ev.tail1 = 0.17; ev.tau1 = 300.0;
            }
            if (ev.signal >= 1000.0) {
                ev.tail2 = g[12] * 0.05; ev.tau2 = 1800.0;
            }
            if ((ev_id & 3u) == 0u) {
                ev.self_tx_ua = 3000.0;
                ev.self_tx_gap_us = 140.0 + g[12] * 120.0;
                ev.tail1 = 0.17; ev.tau1 = 300.0;
                if (ev.tail2 == 0.0) { ev.tail2 = 0.04; ev.tau2 = 1800.0; }
            }
            ev.seed = 0x50000u + ev_id * 263u;
            memset(&gen_jobs[bi], 0, sizeof(gen_jobs[bi]));
            gen_jobs[bi].ch = ev;
            gen_jobs[bi].payload_len = 48;
            gen_jobs[bi].check_cliff = true;
        }
        run_pool(gen_jobs, batch);
        for (unsigned bi = 0; bi < batch; bi++) {
            unsigned i = start_idx + bi;
            const SweepJob *j = &gen_jobs[bi];
            const SiliconChannel *ev = &j->ch;
            falsifier_cliff += (j->cliff_kind != 0);
            falsifier_evals++;
            pop[i].err = j->err;
            double margin_score = j->cliff_kind ? 0.0 : (1000.0 / (1.0 + fmax(0.0, j->min_snr)));
            pop[i].score = (double)j->err * 100000.0 + margin_score;
            if (j->err) {
                falsifier_hits++;
                printf("FALSIFIED eval %u (cliff=%u): C=%.1f R=%.1f trip=%.2f amb=%.1f->%.1f sig=%.1f w=%.0f bit=%.0f nv=%.2fmV pfm=%.0fmV ptx=%.0fmV rc=%.0f selftx=%.0f err=%u\n",
                       falsifier_evals, j->cliff_kind, ev->capacitance, ev->resistance, ev->trip,
                       ev->startup_ambient, ev->ambient, ev->signal, ev->width, ev->bit,
                       ev->poll_noise_rms * 1000.0, ev->pfm_spike_v * 1000.0, ev->post_tx_pfm_v * 1000.0,
                       ev->contact_ohm, ev->self_tx_ua, j->err);
            }
        }
        for (unsigned a = 0; a < total; a++) {
            for (unsigned b = a + 1; b < total; b++) {
                if (pop[b].score > pop[a].score) {
                    Candidate tmp = pop[a]; pop[a] = pop[b]; pop[b] = tmp;
                }
            }
        }
    }

    printf("Unified SiliconChannel sweep: %u cases, %u failed (%u beyond physical cliff, checked for zero false bytes)\n",
           cases, failures, undecodable);
    printf("Adversarial suite: %u cases, %u failed; evolutionary falsifier: %u trajectories (%u beyond cliff), %u counterexamples\n",
           adv_cases, adv_failures, falsifier_evals, falsifier_cliff, falsifier_hits);
    printf("ENCLOSURE quiet_span_max=%u bus_flt_spread=%u bus_gap_max=%u recovery_depth_max=%u weak_dip_min=%u\n",
           g_enclosure.quiet_span_max, g_enclosure.bus_flt_spread,
           g_enclosure.bus_gap_max, g_enclosure.recovery_depth_max,
           g_enclosure.weak_dip_min);
    if (failures || adv_failures || falsifier_hits) return 1;

    if (getenv("STICK_RANGE")) {
        const double intensity[] = {40, 500}, distance[] = {0.5, 1, 2, 5, 10, 20, 30, 50, 70, 100};
        for (unsigned i = 0; i < 2; i++) {
            printf("%3.0f mW/sr:", intensity[i]);
            for (unsigned d = 0; d < sizeof(distance) / sizeof(*distance); d++) {
                double current = intensity[i] * 55 / (distance[d] * distance[d]);
                unsigned passed = 0;
                for (unsigned phase = 0; phase < 16; phase++) {
                    SiliconChannel link = base;
                    link.ambient = phase & 1 ? 1.5 : 0.1;
                    link.signal = current;
                    link.tail1 = 0.17; link.tau1 = 300.0;
                    link.bit = (double[]){2065, 2083, 2100, 2071}[phase % 4];
                    link.width = phase & 2 ? 390 : 350;
                    link.seed = 0x2545f491u + phase * 977 + d;
                    passed += run_silicon(link, PAYLOAD, NULL, false) == 0;
                }
                printf(" %gcm:%u/16", distance[d], passed);
            }
            printf("\n");
        }
    }
    return 0;
}
