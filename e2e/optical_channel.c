/* First-principles ESP32-S3 + BPV10NF electrical/optical simulator feeding the
 * production C decoder. All sweeps, cliff measurements, adversarial torture
 * tests, enclosure checks, and dual evolutionary falsifiers run on one unified
 * SiliconChannel model with real 8-sample async batching and zero training wheels. */
#include "infrared.h"
#include "infrared_decoder.h"
#include "infrared_calibration.h"
#include "diode.h"
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CALIBRATION_SAMPLES
#define CALIBRATION_SAMPLES 4096u
#endif
#ifndef CALIBRATION_TIMEOUT_US
#define CALIBRATION_TIMEOUT_US 25000u
#endif
#ifndef RECHARGE_UNFENCED
#define RECHARGE_UNFENCED 0
#endif

enum { PAYLOAD = 136, MAX_PAYLOAD = 256, MAX_PULSES = 4096 };

enum {
    PAYLOAD_RANDOM = 0,
    PAYLOAD_0X55 = 1,   /* wire 0xFF: start-bit only, maximum quiet gap */
    PAYLOAD_0XAA = 2,   /* wire 0x00: 9 flashes/byte, max tail & background starvation */
    PAYLOAD_ALT = 3,    /* alternating 0x55 / 0xAA */
    PAYLOAD_PROBE = 4,  /* single-byte 0xFC probe */
    PAYLOAD_ALL256 = 5, /* every byte value 0x00..0xFF for slow-pad silent-corruption check */
};

typedef struct { double on, off, scale; } ScaledPulse;

typedef struct {
    double capacitance, resistance, trip, ambient, startup_ambient, signal, bit, width;
    double vdd_v;                /* supply rail (0 => nominal 3.3 V; e.g. 3.10 V hot/low rail) */
    double hyst_v;               /* comparator Schmitt hysteresis (V, e.g. 0.05..0.10 V) */
    double shift, shift_start, shift_cycles;
    double pwm_hz, pwm_ua, pwm_duty;
    double flicker_hz, flicker_pp_ua;
    double cfl_hz, cfl_pp_ua;    /* 40..100 kHz CFL electronic ballast sinusoidal optical ripple */
    double tv_remote_ua;         /* 38 kHz NEC TV remote burst before packet (0 false bytes + clean RX 1ms later) */
    double faceid_ua;            /* 940 nm Face ID / ToF flood pulses (200us..2ms @ 30..60Hz) */
    double hum_60hz_ua;
    double poll_noise_rms, poll_noise_rho; /* poll_noise_rho in [0,0.9): AR(1) band-limited RC poll noise */
    double ripple_v, pfm_spike_v, post_tx_pfm_v, contact_ohm;
    double post_tx_droop_v, post_tx_droop_us; /* post-TX VDD droop recovery ramp (e.g. -60mV, 500us) */
    double pulse_edge_cycles;    /* finite optical rise/fall time (e.g. 24 cyc = 100ns VBP104FAS) */
    double tail1, tau1, tail2, tau2;
    double self_tx_ua, self_tx_gap_us, battery_droop;
    double edge_jitter_cycles;
    double inter_byte_gap_us;
    double ambient_grace_ms;     /* quiet time after startup->runtime ambient switch */
    double lull_ms;              /* quiet noise lull before traffic (non-stationary noise) */
    unsigned payload_mode;
    unsigned min_recovery_rx;    /* >0: 0ms-teleport / mid-packet step check: require >= N valid decoded bytes and 0 silent wrong */
    int immediate_rearm_sample;  /* >=0: inject packet starting N samples after rearm() */
    bool use_startup_ambient, bursty_stalls, no_cal_stalls, nmos_pulldown, hand_ramp;
    bool startup_probe, wrap_ccount, check_no_false_only;
    bool mid_packet_step;        /* ambient jumps right in the middle of the packet */
    unsigned seed;
    unsigned sample_idx;
    bool in_burst, cal_phase, lull_phase;
    ScaledPulse pulses[MAX_PULSES];
    unsigned count, cursor;
    double now, traffic_start, tx_end_cycle, last_v, ar1_noise, tv_burst_start;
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
    if (!c->cal_phase && c->mid_packet_step && c->use_startup_ambient) {
        double mid = c->traffic_start + 32.0 * 10.0 * c->bit;
        base = (at < mid) ? c->startup_ambient : c->ambient;
    }
    if (!c->cal_phase && c->shift_cycles > 0.0) {
        double drift = fmin(1.0, fmax(0.0, (at - c->shift_start) / c->shift_cycles));
        base *= (1.0 + c->shift * drift);
    }
    double fhz = c->flicker_hz > 0.0 ? c->flicker_hz : 120.0;
    double ripple;
    if (c->flicker_pp_ua > 0.0) {
        ripple = 0.5 * c->flicker_pp_ua * fast_sin_turns(at * (fhz / 240000000.0));
    } else {
        /* Smooth ambient-proportional 120 Hz room ripple: matches 0.3 uA at <= 1.5 uA
         * and 2.5 uA at 15.0 uA without a 4 ns step discontinuity at 15.0 uA. */
        double amp = fmin(3.5, fmax(0.3, 0.3 + (base - 1.5) * (2.2 / 13.5)));
        ripple = amp * (1.0 + fast_sin_turns(at * (fhz / 240000000.0)));
    }
    double hum = c->hum_60hz_ua != 0.0
        ? c->hum_60hz_ua * fast_sin_turns(at * (60.0 / 240000000.0) + 0.11140846) : 0.0;
    double ramp = c->hand_ramp ? 0.4 * fmax(0.0, 1.0 - fabs((at - c->traffic_start) / 480000.0 - 1.0)) : 0.0;
    double cur = base + ripple + hum + ramp;
    return cur > 0.02 ? cur : 0.02;
}

static inline double sil_vdd_at(const SiliconChannel *c, double at)
{
    double vdd = c->vdd_v > 0.0 ? c->vdd_v : 3.3;
    if (c->post_tx_droop_v > 0.0 && c->tx_end_cycle > 0.0 && at >= c->tx_end_cycle) {
        double tau_cyc = (c->post_tx_droop_us > 0.0 ? c->post_tx_droop_us : 500.0) * 240.0;
        double since = at - c->tx_end_cycle;
        if (since < tau_cyc * 10.0) {
            vdd -= c->post_tx_droop_v * exp(-since / tau_cyc);
        }
    }
    return vdd > 2.5 ? vdd : 2.5;
}

static inline double sil_current_fast(const SiliconChannel *c, double slow_amb, double at, unsigned *hint)
{
    double cur = slow_amb;
    if (c->pwm_hz > 0.0 && c->pwm_ua > 0.0) {
        double duty = (c->pwm_duty > 0.0 && c->pwm_duty < 1.0) ? c->pwm_duty : 0.5;
        double phase = at * (c->pwm_hz / 240000000.0);
        if (phase - floor(phase) < duty) cur += c->pwm_ua;
    }
    if (c->cfl_hz > 0.0 && c->cfl_pp_ua > 0.0) {
        cur += 0.5 * c->cfl_pp_ua * (1.0 + fast_sin_turns(at * (c->cfl_hz / 240000000.0)));
    }
    if (!c->cal_phase && c->tv_remote_ua > 0.0 && c->tv_burst_start > 0.0) {
        /* 38 kHz NEC TV remote burst: 9 ms AGC mark + 4.5 ms space + 8 x (560us mark + 560us space). */
        double dt_us = (at - c->tv_burst_start) * (1.0 / 240.0);
        bool env = false;
        if (dt_us >= 0.0 && dt_us < 9000.0) {
            env = true;
        } else if (dt_us >= 13500.0 && dt_us < 13500.0 + 8.0 * 1120.0) {
            double slot = fmod(dt_us - 13500.0, 1120.0);
            env = (slot < 560.0);
        }
        if (env) {
            double ph = at * (38000.0 / 240000000.0);
            if (ph - floor(ph) < 0.5) cur += c->tv_remote_ua;
        }
    }
    if (!c->cal_phase && c->faceid_ua > 0.0) {
        /* 940 nm Apple Face ID / ToF flood pulses: 600 us flood bursts at 60 Hz. */
        double phase_us = fmod(at * (1.0 / 240.0), 16666.7);
        if (phase_us >= 2000.0 && phase_us < 2600.0) {
            cur += c->faceid_ua;
        }
    }
    unsigned idx = *hint;
    while (idx < c->count && c->pulses[idx].off <= at) idx++;
    *hint = idx;
    if (idx < c->count && at >= c->pulses[idx].on && at < c->pulses[idx].off) {
        double pcur = c->pulses[idx].scale;
        if (c->pulse_edge_cycles > 0.0) {
            double e = c->pulse_edge_cycles;
            double tr = at - c->pulses[idx].on;
            double tf = c->pulses[idx].off - at;
            double ramp = 1.0;
            if (tr < e) ramp = tr / e;
            if (tf < e && tf / e < ramp) ramp = tf / e;
            pcur *= ramp;
        }
        cur += pcur;
    }
    if ((c->tail1 > 0.0 || c->tail2 > 0.0) && idx > 0) {
        for (int k = (int)idx - 1; k >= 0 && k >= (int)idx - 6; k--) {
            double since = at - c->pulses[k].off;
            if (since >= 0.0) {
                double pk = c->pulses[k].scale;
                if (c->tail1 > 0.0 && since < c->tau1 * 12.0) cur += pk * c->tail1 * exp(-since / c->tau1);
                if (c->tail2 > 0.0 && since < c->tau2 * 10.0) cur += pk * c->tail2 * exp(-since / c->tau2);
            }
        }
    }
    return cur;
}

static inline double sil_poll_noise(SiliconChannel *c, double poll_t)
{
    if (c->lull_phase) return 0.0;
    double nv = 0.0;
    if (c->poll_noise_rms > 0.0) {
        double g = sil_gauss(c);
        if (c->poll_noise_rho > 0.0) {
            double rho = c->poll_noise_rho;
            c->ar1_noise = rho * c->ar1_noise + sqrt(1.0 - rho * rho) * g;
            nv = c->poll_noise_rms * c->ar1_noise;
        } else {
            nv = c->poll_noise_rms * g;
        }
    }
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
        if (since_us >= 0.0 && since_us <= 8000.0 && ((uint64_t)poll_t) % 4800u < 160u) {
            nv += c->post_tx_pfm_v;
        }
    }
    return nv;
}

/* Poll-by-poll model of infrared_measure.S on real ESP32-S3 silicon.
 * When RECHARGE_UNFENCED=1 (no memw after GPIO_OUTPUT_ENABLE_SET), burst APB
 * stalls coalesce the posted W1TS with the following IO_MUX/W1TC writes,
 * collapsing the recharge hold from ~130 ns to ~25 ns. */
static InfraredObservation measure_silicon(SiliconChannel *c, unsigned blocks)
{
    bool stalls_active = c->bursty_stalls && !(c->no_cal_stalls && c->cal_phase);
    if (stalls_active) {
        if (!c->in_burst && sil_rng(c) % 1200u == 0u) c->in_burst = true;
        else if (c->in_burst && sil_rng(c) % 600u == 0u) c->in_burst = false;
    } else {
        c->in_burst = false;
    }
    unsigned stall_rel = 0, stall_pull = 0, stall_loop = 0, stall_rech = 0;
    if (stalls_active) {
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
    unsigned pull_reads = (INFRARED_MEASUREMENT_BLOCKS - blocks) * 18u - 3u;
    while (c->cursor < c->count && c->pulses[c->cursor].off + 40000.0 < release) c->cursor++;
    unsigned hint = c->cursor;

    // Finite .Lrecharge drive through ESP32-S3 PMOS R_ON (~40 ohm) + CN2 contact resistance.
    // Without memw after W1TS, an APB stall coalesces W1TS with IO_MUX/W1TC (~25 ns hold).
    double rech_ns = 130.0;
#if RECHARGE_UNFENCED
    if (c->in_burst && stall_rel >= 12u) {
        rech_ns = 25.0;
    }
#endif
    double vdd_now = sil_vdd_at(c, release);
    double trip_eff = c->trip * (vdd_now / 3.3) - 0.5 * c->hyst_v;
    if (trip_eff < 0.4) trip_eff = 0.4;
    double slow_amb = sil_slow_ambient(c, release + 200.0);
    double r_drv = 40.0 + c->contact_ohm;
    double rech_cur = sil_current_fast(c, slow_amb, release - 16.0, &hint);
    double v_eq = fmax(-0.48, vdd_now - rech_cur * 1e-6 * r_drv);
    double tau_ns = fmax(0.5, r_drv * 1e-3 * sil_cap(c, c->last_v));
    double voltage = v_eq + (c->last_v - v_eq) * exp(-rech_ns / tau_ns);
    double at = release;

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
            if (voltage + sil_poll_noise(c, poll_t) <= trip_eff) {
                double a9 = poll_t + 4.0 + (p > 0 && p < flt_reads ? 1.0 : 0.0);
                unsigned dur = (unsigned)llround(a9 - release);
                unsigned gap = p == 0 ? (unsigned)llround((a9 - a7) - 4.0)
                    : p == flt_reads ? 5u + extra_u : 3u + extra_u;
                if (gap < 2u) gap = 2u;
                uint8_t flags = 0;
                if (gap > 255u) { flags = INFRARED_ERROR_ACQUISITION_GAP; gap = 0; }
                c->last_v = sil_step_v(c, voltage, 12.0, sil_current_fast(c, slow_amb, a9, &hint), false);
                double batch_end = ((++c->sample_idx & 7u) == 0u) ? 45.0 : 0.0;
                c->now = fmax(release + (double)INFRARED_MIN_SAMPLE_CYCLES, a9 + 64.0 + batch_end + stall_rech);
                return (InfraredObservation){
                    .end_cycle = (uint32_t)llround(a9), .duration = (uint16_t)dur,
                    .flags = flags, .sample_gap_cycles = (uint8_t)gap,
                    .signal_duration = (uint16_t)dur, .floating_cycles = 0
                };
            }
        }
    }

    double a7_pull, pull_at;
    unsigned floating;
    if (blocks == 0u) {
        /* Matches fixed infrared_measure.S: pull-down enabled BEFORE W1TC. */
        a7_pull = a7;
        pull_at = release;
        floating = 0u;
    } else {
        a7_pull = at + 2.0;
        pull_at = ceil((a7_pull + 14.0 + stall_pull) / 3.0) * 3.0;
        while (at < pull_at) {
            double step = fmin(pull_at - at, 2.0);
            double cur = sil_current_fast(c, slow_amb, at + step * 0.5, &hint);
            voltage = sil_step_v(c, voltage, step, cur, false);
            at += step;
        }
        floating = (unsigned)llround(pull_at - release);
    }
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
        if (voltage + sil_poll_noise(c, poll_t) <= trip_eff) {
            double a9 = poll_t + 4.0 + (p > 0 ? 1.0 : 0.0);
            unsigned dur = (unsigned)llround(a9 - release);
            int g = p == 0 ? (int)llround((a9 - a7_pull) - (blocks ? 2.0 : 4.0)) : (int)(3u + (unsigned)extra_loop);
            unsigned gap = g < 2 ? 2u : (unsigned)g;
            uint8_t flags = 0;
            if (gap > 255u) { flags = INFRARED_ERROR_ACQUISITION_GAP; gap = 0; }
            unsigned sig = floating ? (dur - floating + flt_reads * 2u) : dur;
            c->last_v = sil_step_v(c, voltage, 12.0, sil_current_fast(c, slow_amb, a9, &hint), true);
            double batch_end = ((++c->sample_idx & 7u) == 0u) ? 45.0 : 0.0;
            c->now = fmax(release + (double)INFRARED_MIN_SAMPLE_CYCLES, a9 + 64.0 + batch_end + stall_rech);
            return (InfraredObservation){
                .end_cycle = (uint32_t)llround(a9), .duration = (uint16_t)dur,
                .flags = flags, .sample_gap_cycles = (uint8_t)gap,
                .signal_duration = (uint16_t)sig, .floating_cycles = (uint16_t)floating
            };
        }
    }
    double a9 = pull_at + 4.0 + pull_reads * 2.0 + 6.0;
    unsigned dur = (unsigned)llround(a9 - release);
    unsigned sig = floating ? (dur - floating + flt_reads * 2u) : dur;
    c->last_v = voltage;
    double batch_end = ((++c->sample_idx & 7u) == 0u) ? 45.0 : 0.0;
    c->now = a9 + 64.0 + batch_end + stall_rech;
    return (InfraredObservation){
        .end_cycle = (uint32_t)llround(a9), .duration = (uint16_t)dur,
        .flags = INFRARED_ERROR_ACQUISITION_GAP, .sample_gap_cycles = 0,
        .signal_duration = (uint16_t)sig, .floating_cycles = (uint16_t)floating
    };
}

static void fill_payload(unsigned char *bytes, unsigned len, unsigned mode, unsigned seed)
{
    for (unsigned i = 0; i < len; i++) {
        switch (mode) {
        case PAYLOAD_0X55: bytes[i] = 0x55u; break;  /* wire 0xFF (0x55 ^ 0xAA) -> wait: emit_bytes emits raw wire! */
        case PAYLOAD_0XAA: bytes[i] = 0xAAu; break;
        case PAYLOAD_ALT:  bytes[i] = (i & 1u) ? 0xAAu : 0x55u; break;
        case PAYLOAD_PROBE: bytes[i] = 0xFCu ^ 0xAAu; break;
        case PAYLOAD_ALL256: bytes[i] = (unsigned char)i; break;
        default: bytes[i] = (unsigned char)(i * 73u + seed); break;
        }
    }
    /* Note: emit_bytes puts bytes[i] directly on the wire; decoder XORs with 0xAA.
     * So wire 0xFF (start-bit only) = logical 0x55 -> put 0xFF on wire.
     * Wire 0x00 (9 flashes/byte)   = logical 0xAA -> put 0x00 on wire. */
    if (mode == PAYLOAD_0X55) {
        memset(bytes, 0xFF, len);
    } else if (mode == PAYLOAD_0XAA) {
        memset(bytes, 0x00, len);
    } else if (mode == PAYLOAD_ALT) {
        for (unsigned i = 0; i < len; i++) bytes[i] = (i & 1u) ? 0x00u : 0xFFu;
    }
}

static void emit_bytes(SiliconChannel *c, const unsigned char *bytes, unsigned count,
                       double start, double droop)
{
    double jmax = c->edge_jitter_cycles > 0.0 ? c->edge_jitter_cycles : 24.0;
    double byte_t = start;
    for (unsigned i = 0; i < count; i++) {
        double scale = 1.0 - droop * ((double)i / (double)(count > 1 ? count - 1 : 1));
        unsigned serial = 0x200u | ((unsigned)bytes[i] << 1);
        for (unsigned bit = 0; bit < 10; bit++) {
            if (!(serial & (1u << bit)) && c->count < MAX_PULSES) {
                double u = ((double)(sil_rng(c) & 0xffffu) / 32767.5) - 1.0;
                double jitter = u * jmax;
                double on = byte_t + bit * c->bit + jitter;
                c->pulses[c->count++] = (ScaledPulse){on, on + c->width, c->signal * scale};
            }
        }
        byte_t += 10.0 * c->bit;
        if (c->inter_byte_gap_us > 0.0 && i + 1u < count) {
            /* Vary pause between 0.25x and 1.0x configured inter-byte gap (AUXSPI / H8 ISR). */
            double frac = 0.25 + 0.75 * ((double)(sil_rng(c) & 0xffu) / 255.0);
            byte_t += c->inter_byte_gap_us * frac * 240.0;
        }
    }
}

/* Decoder-independent first-principles physical observability check.
 * NEVER uses firmware timeout caps (INFRARED_MEASUREMENT_BLOCKS) to excuse
 * slow pads, and NEVER skips checking zero silent false bytes!
 * Returns 0 if physically decodable, 1 if beyond true physical cliff
 * (Nyquist bit-aliasing, fused recovery tail, or buried below noise floor). */
static unsigned channel_beyond_physical_cliff(SiliconChannel c)
{
    c.cal_phase = false;
    c.use_startup_ambient = false;
    c.mid_packet_step = false;
    c.lull_phase = false;
    c.shift = 0.0;
    c.shift_cycles = 0.0;
    c.count = c.cursor = 0;
    c.now = 10000.0;
    c.last_v = 3.3;
    c.bursty_stalls = false;

    /* 1. Compute true physical pulled discharge time (independent of firmware cap). */
    double v = 3.3;
    double rc_cycles = 0.0;
    double amb = fmax(0.02, c.ambient);
    while (v > c.trip && rc_cycles < 4000.0) {
        v = sil_step_v(&c, v, 2.0, amb, true);
        rc_cycles += 2.0;
    }
    /* Nyquist aliasing cliff: even with pure pull-down (0 floating), if one dark
     * observation + overhead exceeds the inter-pulse dark interval (bit - width),
     * consecutive zero-bits can alias into one sample. */
    if (rc_cycles + 68.0 > c.bit - c.width) {
        return 1;
    }

    /* 2. Recovery-tail saturation cliff: diode tail keeps pin saturated into next bit. */
    SiliconChannel clean = c;
    clean.poll_noise_rms = 0.0;
    clean.ripple_v = 0.0;
    clean.pfm_spike_v = 0.0;
    clean.post_tx_pfm_v = 0.0;
    InfraredCalibration cal = {.floating_blocks = INFRARED_INITIAL_FLOAT_BLOCKS};
    unsigned cal_guard = 0;
    while (!cal.ready && cal_guard++ < 64) {
        unsigned longest = 0;
        bool deadzone = true;
        for (unsigned i = 0; i < 8; i++) {
            InfraredObservation o = measure_silicon(&clean, cal.floating_blocks);
            if (o.duration > longest) longest = o.duration;
            if (!o.floating_cycles || o.duration > o.floating_cycles + 10u) deadzone = false;
        }
        infrared_calibration_observe(&cal, longest, deadzone);
    }
    double float_cyc = cal.floating_blocks ? cal.floating_blocks * 36.0 + 18.0 : 18.0;
    double sat_ua = c.capacitance * (3.3 - c.trip) * 240.0 / float_cyc;
    if (c.tail1 > 0.0) {
        double tail_start = c.signal * c.tail1;
        if (tail_start > sat_ua && c.tau1 * log(tail_start / sat_ua) + c.width > c.bit - 40.0) {
            return 1;
        }
    }
    if (c.tail2 > 0.0) {
        double tail2_start = c.signal * c.tail2;
        if (tail2_start > sat_ua && c.tau2 * log(tail2_start / sat_ua) + c.width > c.bit - 40.0) {
            return 1;
        }
    }

    /* 3. Information-theoretic SNR cliff: measure noiseless worst-case split-pulse
     *    timing dip (at the peak of any 100/120 Hz lighting flicker wave, which a
     *    4.2 ms packet is guaranteed to cross) vs true within-window quiet timing noise. */
    SiliconChannel crest = clean;
    if (c.flicker_pp_ua > 0.0) {
        crest.ambient = c.ambient + 0.5 * c.flicker_pp_ua;
        crest.flicker_pp_ua = 0.0;
    }
    InfraredObservation quiet = measure_silicon(&crest, cal.floating_blocks);
    if (quiet.flags & INFRARED_ERROR_ACQUISITION_GAP) {
        /* If firmware timed out even though true RC < bit - width, that's a
         * FIRMWARE BUG, NOT a physical cliff! Return 0 so the test FAILS! */
        return 0;
    }
    double rel0_ref = ceil((crest.now + 14.0) / 3.0) * 3.0;
    double sample_end0 = rel0_ref + quiet.duration;
    double next_start = fmax(rel0_ref + (double)INFRARED_MIN_SAMPLE_CYCLES, sample_end0 + 52.0);
    double rel1_ref = ceil((next_start + 14.0) / 3.0) * 3.0;
    double centers[2] = {
        0.5 * (sample_end0 + rel1_ref),
        0.5 * (rel0_ref + sample_end0)
    };
    int worst_peak = INT_MAX, worst_pair = INT_MAX;
    for (unsigned ph = 0; ph < 2; ph++) {
        SiliconChannel lit = crest;
        double p_on = centers[ph] - c.width * 0.5;
        lit.pulses[0] = (ScaledPulse){p_on, p_on + c.width, c.signal * (1.0 - c.battery_droop)};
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
    if (worst_peak < 3 && worst_pair < 4) {
        return 2;
    }
    SiliconChannel noisy = c;
    if (c.flicker_pp_ua > 0.0) {
        noisy.ambient = c.ambient + 0.5 * c.flicker_pp_ua;
        noisy.flicker_pp_ua = 0.0;
    }
    noisy.now = 1000000.0;
    noisy.seed = 0x12345678u;
    noisy.tx_end_cycle = noisy.post_tx_pfm_v > 0.0 ? 1000000.0 - 1000.0 * 240.0 : 0.0;
    unsigned noise_pp = 0;
    for (unsigned w = 0; w < 32u; w++) {
        unsigned lo = UINT16_MAX, hi = 0;
        for (unsigned i = 0; i < 64u; i++) {
            InfraredObservation o = measure_silicon(&noisy, cal.floating_blocks);
            if (o.signal_duration < lo) lo = o.signal_duration;
            if (o.signal_duration > hi) hi = o.signal_duration;
        }
        unsigned span = hi > lo ? hi - lo : 0;
        if (span > noise_pp) noise_pp = span;
    }
    /* Under correlated square-wave PWM (pwm_ua > 0), interference stays flat
     * across consecutive samples so 2-sample summing cannot beat single-sample
     * peak SNR; under uncorrelated noise/PFM, require both peak and pair below floor. */
    bool peak_buried = (double)worst_peak <= 1.35 * (double)noise_pp + 3.0;
    bool pair_buried = (double)worst_pair <= 1.75 * (double)noise_pp + 4.0;
    if (noise_pp > INFRARED_MAX_QUIET_VARIATION ||
        (peak_buried && (pair_buried || c.pwm_ua > 0.0 || c.cfl_pp_ua > 0.0))) {
        return 2;
    }
    return 0;
}

typedef struct {
    unsigned errors;
    unsigned wrong_silent;
    unsigned reconfigures;
    double min_snr;
} RunOutcome;

/* Faithful dual-core model of infrared_esp32.c:
 * - CPU1 captures batches of INFRARED_CAPTURE_BATCH (8) observations.
 * - CPU0 runs infrared_decoder_consume() + infrared_calibration_adapt() on each batch.
 * - RECEIVE_RECONFIGURE takes effect on the NEXT CPU1 batch boundary (real cross-core lag).
 * - Startup noise calibration respects both CALIBRATION_SAMPLES and CALIBRATION_TIMEOUT_US. */
static RunOutcome run_silicon_full(SiliconChannel c, unsigned payload_len, bool record_enclosure)
{
    unsigned char bytes[MAX_PAYLOAD];
    if (payload_len > MAX_PAYLOAD) payload_len = MAX_PAYLOAD;
    fill_payload(bytes, payload_len, c.payload_mode, c.seed);
    c.now = c.wrap_ccount ? (double)UINT32_MAX - 3000000.0 : 10000.0;
    c.last_v = c.vdd_v > 0.0 ? c.vdd_v : 3.3;
    c.ar1_noise = 0.0;
    c.tx_end_cycle = 0.0;
    c.tv_burst_start = 0.0;
    c.cal_phase = true;
    c.lull_phase = false;
    c.count = c.cursor = 0;
    c.traffic_start = 1e18;

    if (c.startup_probe) {
        unsigned char probe = 0x56;
        emit_bytes(&c, &probe, 1, c.now + 400000.0, 0.0);
    }

    double cal_deadline = c.now + (double)CALIBRATION_TIMEOUT_US * 240.0;
    InfraredCalibration cal = {.floating_blocks = INFRARED_INITIAL_FLOAT_BLOCKS};
    unsigned cal_guard = 0;
    while (!cal.ready && c.now < cal_deadline && cal_guard++ < 128) {
        unsigned longest = 0;
        bool deadzone = true;
        for (unsigned i = 0; i < INFRARED_CAPTURE_BATCH; i++) {
            InfraredObservation o = measure_silicon(&c, cal.floating_blocks);
            if (o.duration > longest) longest = o.duration;
            if (!o.floating_cycles || o.duration > o.floating_cycles + 10u) deadzone = false;
        }
        infrared_calibration_observe(&cal, longest, deadzone);
    }
    if (!cal.ready) cal.ready = true;
    /* Mirror capture_loop()'s 16-sample direct-pulled pad probe right after settling. */
    if (cal.floating_blocks > 0u) {
        for (unsigned k = 0; k < 16u; k++) {
            InfraredObservation o = measure_silicon(&c, 0u);
            cal.probe_dur[k] = o.duration;
            cal.probe_flt[k] = o.floating_cycles;
        }
        infrared_calibration_finish_probe(&cal);
    }

    InfraredObservation startup[CALIBRATION_SAMPLES];
    unsigned startup_n = 0;
    while (startup_n < CALIBRATION_SAMPLES && c.now < cal_deadline) {
        startup[startup_n++] = measure_silicon(&c, cal.floating_blocks);
    }
    if (startup_n == 0) {
        return (RunOutcome){ .errors = payload_len, .wrong_silent = 0, .min_snr = 0.0 };
    }

    EnclosureStats local_enc = { .weak_dip_min = UINT16_MAX };
    if (record_enclosure && !c.startup_probe && startup_n >= 64u) {
        unsigned flt_min = UINT16_MAX, flt_max = 0;
        for (unsigned i = 0; i < startup_n; i++) {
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
        for (unsigned w = 0; w + 64u <= startup_n; w += 64u) {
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
    infrared_decoder_set_pad_probe(&dec, cal.floating_blocks,
                                   cal.probe_median_dur, cal.probe_median_flt);
    infrared_decoder_measure_noise(&dec, startup, startup_n);
    unsigned seed_pos = startup_n > 256u ? startup_n - 256u : 0u;
    while (seed_pos < startup_n) {
        unsigned consumed;
        InfraredDecodedByte b;
        infrared_decoder_consume(&dec, startup + seed_pos, startup_n - seed_pos, &consumed, &b);
        seed_pos += consumed;
    }
    infrared_decoder_rearm(&dec);

    InfraredCalibration live_cal = { .floating_blocks = cal.floating_blocks, .ready = true };
    unsigned cpu1_blocks = cal.floating_blocks;
    bool pending_reconfig = false;
    bool pending_rearm = false;
    unsigned pending_blocks = cpu1_blocks;
    unsigned reconfigures = 0;

    c.cal_phase = false;
    c.count = c.cursor = 0;

    /* Optional non-stationary quiet lull before traffic (tests whether live noise
     * tracking dangerously collapses jitter_allowance_q8 below real burst noise). */
    if (c.lull_ms > 0.0) {
        c.lull_phase = true;
        double lull_end = c.now + c.lull_ms * 240000.0;
        while (c.now < lull_end) {
            InfraredObservation batch[INFRARED_CAPTURE_BATCH];
            uint8_t bflag = 0;
            if (pending_reconfig) {
                cpu1_blocks = pending_blocks;
                bflag = INFRARED_OBSERVATION_RECONFIGURE;
                pending_reconfig = false;
                reconfigures++;
            }
            for (unsigned k = 0; k < INFRARED_CAPTURE_BATCH; k++) {
                batch[k] = measure_silicon(&c, cpu1_blocks);
            }
            batch[0].flags |= bflag;
            unsigned pos = 0;
            while (pos < INFRARED_CAPTURE_BATCH) {
                unsigned consumed;
                InfraredDecodedByte b;
                bool got = infrared_decoder_consume(&dec, batch + pos, INFRARED_CAPTURE_BATCH - pos, &consumed, &b);
                for (unsigned i = 0; i < consumed; i++) {
                    if (batch[pos + i].flags & INFRARED_OBSERVATION_RECONFIGURE) {
                        infrared_decoder_set_window(&dec, live_cal.floating_blocks);
                        live_cal.ready = true;
                        live_cal.dark_streak = live_cal.dark_longest = 0;
                        live_cal.bright_streak = live_cal.bright_longest = 0;
                        live_cal.deadzone_streak = 0;
                    }
                }
                if (live_cal.ready && (!got || (b.errors & INFRARED_ERROR_ACQUISITION_GAP))) {
                    bool idle = dec.background_ready && !dec.receiving_byte && !dec.pulse.active;
                    for (unsigned i = 0; i < consumed; i++) {
                        bool timed_out = (batch[pos + i].flags & INFRARED_ERROR_ACQUISITION_GAP) != 0;
                        InfraredAdaptAction act = infrared_calibration_adapt(
                            &live_cal, batch[pos + i].duration, batch[pos + i].floating_cycles, timed_out, idle);
                        if (act != INFRARED_ADAPT_NONE) {
                            live_cal.ready = false;
                            if (act == INFRARED_ADAPT_NOW) {
                                pending_reconfig = true;
                                pending_blocks = live_cal.floating_blocks;
                            }
                            break;
                        }
                    }
                }
                pos += consumed;
            }
        }
        c.lull_phase = false;
    }

    if (c.immediate_rearm_sample >= 0) {
        /* Exact sample-0..N arrival immediately after infrared_decoder_rearm(). */
        c.traffic_start = c.now + 30.0 + c.immediate_rearm_sample * 620.0;
    } else if (c.self_tx_ua > 0.0) {
        if (c.use_startup_ambient && c.ambient_grace_ms > 0.0) {
            double pre_end = c.now + 240000.0 * c.ambient_grace_ms;
            while (c.now < pre_end) {
                InfraredObservation batch[INFRARED_CAPTURE_BATCH];
                uint8_t bflag = 0;
                if (pending_reconfig) {
                    cpu1_blocks = pending_blocks;
                    bflag = INFRARED_OBSERVATION_RECONFIGURE;
                    pending_reconfig = false;
                    reconfigures++;
                }
                for (unsigned k = 0; k < INFRARED_CAPTURE_BATCH; k++) {
                    batch[k] = measure_silicon(&c, cpu1_blocks);
                }
                batch[0].flags |= bflag;
                unsigned pos = 0;
                while (pos < INFRARED_CAPTURE_BATCH) {
                    unsigned consumed;
                    InfraredDecodedByte b;
                    bool got = infrared_decoder_consume(&dec, batch + pos, INFRARED_CAPTURE_BATCH - pos, &consumed, &b);
                    for (unsigned i = 0; i < consumed; i++) {
                        if (batch[pos + i].flags & INFRARED_OBSERVATION_RECONFIGURE) {
                            infrared_decoder_set_window(&dec, live_cal.floating_blocks);
                            live_cal.ready = true;
                            live_cal.dark_streak = live_cal.dark_longest = 0;
                            live_cal.bright_streak = live_cal.bright_longest = 0;
                            live_cal.deadzone_streak = 0;
                        }
                    }
                    if (live_cal.ready && (!got || (b.errors & INFRARED_ERROR_ACQUISITION_GAP))) {
                        bool idle = dec.background_ready && !dec.receiving_byte && !dec.pulse.active;
                        for (unsigned i = 0; i < consumed; i++) {
                            bool timed_out = (batch[pos + i].flags & INFRARED_ERROR_ACQUISITION_GAP) != 0;
                            InfraredAdaptAction act = infrared_calibration_adapt(
                                &live_cal, batch[pos + i].duration, batch[pos + i].floating_cycles, timed_out, idle);
                            if (act != INFRARED_ADAPT_NONE) {
                                live_cal.ready = false;
                                if (act == INFRARED_ADAPT_NOW) {
                                    pending_reconfig = true;
                                    pending_blocks = live_cal.floating_blocks;
                                }
                                break;
                            }
                        }
                    }
                    pos += consumed;
                }
            }
            /* Deferred reconfigure applies cleanly at the end of RECEIVE_TRANSMIT. */
            if (!live_cal.ready && live_cal.floating_blocks != cpu1_blocks) {
                cpu1_blocks = live_cal.floating_blocks;
                pending_reconfig = true;
                pending_blocks = cpu1_blocks;
            }
            infrared_decoder_rearm(&dec);
        }
        double tx_end = c.now - 12000.0;
        c.tx_end_cycle = tx_end;
        for (int k = 0; k < 20; k++) {
            double on = tx_end - (20 - k) * 2083.0;
            c.pulses[c.count++] = (ScaledPulse){on, on + 390.0, c.self_tx_ua};
        }
        /* Match infrared_esp32.c:235 — RECEIVE_TRANSMIT always flags batch[0]
         * with INFRARED_OBSERVATION_REARM when returning to RECEIVE_LISTEN. */
        pending_rearm = true;
        c.traffic_start = tx_end + c.self_tx_gap_us * 240.0;
    } else if (c.tv_remote_ua > 0.0) {
        /* 38 kHz NEC TV remote burst (22.5 ms long) followed 1.0 ms later by real packet. */
        c.tv_burst_start = c.now + 240000.0; /* 1 ms after cal */
        c.traffic_start = c.tv_burst_start + (22500.0 + 1000.0) * 240.0 + (c.seed % 2083u);
    } else if (c.faceid_ua > 0.0 && !c.check_no_false_only) {
        /* Let one 600 us Face ID 940 nm flood pulse hit idle line, then send real packet 1 ms later. */
        c.traffic_start = c.now + 18.0 * 240000.0 + (c.seed % 2083u);
    } else {
        double grace_cyc = c.use_startup_ambient && !c.mid_packet_step
            ? c.ambient_grace_ms * 240000.0 : 80000.0;
        c.traffic_start = c.now + grace_cyc + (c.seed % 2083u);
        if (c.shift_cycles == 120000.0) {
            c.shift_start = c.now;
            c.traffic_start += 1000000.0;
        } else if (c.shift_cycles > 0.0) {
            c.shift_start = c.traffic_start;
        }
        if (c.post_tx_pfm_v > 0.0) c.tx_end_cycle = c.traffic_start - 900.0 * 240.0;
    }
    emit_bytes(&c, bytes, payload_len, c.traffic_start, c.battery_droop);

    double pkt_span = payload_len * (10.0 * c.bit + c.inter_byte_gap_us * 240.0);
    double end = c.traffic_start + pkt_span + 300000.0;
    unsigned rx = 0, errors = 0, wrong = 0, recovered_good = 0;
    bool had_error = false;
    double min_snr = 1e9;
    bool prev_sat = false;
    unsigned bg_est = startup[startup_n - 1].signal_duration;
    unsigned max_pkt_dip = 0;

    while (c.now < end) {
        /* CPU1 generates one 8-sample batch before checking requested_mode. */
        InfraredObservation batch[INFRARED_CAPTURE_BATCH];
        uint8_t bflag = 0;
        if (pending_reconfig) {
            cpu1_blocks = pending_blocks;
            bflag |= INFRARED_OBSERVATION_RECONFIGURE;
            pending_reconfig = false;
            reconfigures++;
        }
        if (pending_rearm) {
            bflag |= INFRARED_OBSERVATION_REARM;
            pending_rearm = false;
        }
        for (unsigned k = 0; k < INFRARED_CAPTURE_BATCH; k++) {
            batch[k] = measure_silicon(&c, cpu1_blocks);
            if (record_enclosure && c.now >= c.traffic_start) {
                if (prev_sat && batch[k].floating_cycles > 0 && bg_est > batch[k].signal_duration) {
                    unsigned rec = bg_est - batch[k].signal_duration;
                    if (rec > local_enc.recovery_depth_max) local_enc.recovery_depth_max = rec;
                }
                prev_sat = (batch[k].floating_cycles == 0 && cpu1_blocks > 0);
                if (bg_est > batch[k].signal_duration) {
                    unsigned dip = bg_est - batch[k].signal_duration;
                    if (dip > max_pkt_dip) max_pkt_dip = dip;
                }
            }
        }
        batch[0].flags |= bflag;

        /* CPU0 drains the batch exactly as infrared_esp32.c:729-791 does. */
        unsigned pos = 0;
        while (pos < INFRARED_CAPTURE_BATCH) {
            unsigned consumed;
            InfraredDecodedByte b;
            bool got = infrared_decoder_consume(&dec, batch + pos, INFRARED_CAPTURE_BATCH - pos, &consumed, &b);
            for (unsigned i = 0; i < consumed; i++) {
                if (batch[pos + i].flags & INFRARED_OBSERVATION_RECONFIGURE) {
                    infrared_decoder_set_window(&dec, live_cal.floating_blocks);
                    live_cal.ready = true;
                    live_cal.dark_streak = live_cal.dark_longest = 0;
                    live_cal.bright_streak = live_cal.bright_longest = 0;
                    live_cal.deadzone_streak = 0;
                }
            }
            if (live_cal.ready && (!got || (b.errors & INFRARED_ERROR_ACQUISITION_GAP))) {
                bool idle = dec.background_ready && !dec.receiving_byte && !dec.pulse.active;
                for (unsigned i = 0; i < consumed; i++) {
                    bool timed_out = (batch[pos + i].flags & INFRARED_ERROR_ACQUISITION_GAP) != 0;
                    InfraredAdaptAction act = infrared_calibration_adapt(
                        &live_cal, batch[pos + i].duration, batch[pos + i].floating_cycles, timed_out, idle);
                    if (act != INFRARED_ADAPT_NONE) {
                        live_cal.ready = false;
                        if (act == INFRARED_ADAPT_NOW) {
                            pending_reconfig = true;
                            pending_blocks = live_cal.floating_blocks;
                        }
                        break;
                    }
                }
            }
            pos += consumed;
            if (got) {
                /* Any error-free byte completing before traffic_start is a false byte! */
                if ((int32_t)(b.completed_cycle - (uint32_t)llround(c.traffic_start)) < 0) {
                    if (!b.errors) {
                        wrong++;
                        errors++;
                    }
                    continue;
                }
                double allow = (double)(dec.jitter_allowance_q8 * 16u);
                if (allow < 1.0) allow = 1.0;
                double snr = (double)dec.byte_peak_depth / allow;
                if (snr < min_snr) min_snr = snr;
                if (c.min_recovery_rx > 0u) {
                    /* Constant-byte (0xAA -> 0x00) livelock recovery check: every
                     * error-free byte after an instantaneous 0ms ambient teleport
                     * must match bytes[0] ^ 0xaa with zero silent corruption. */
                    if (!b.errors) {
                        if (b.value == (bytes[0] ^ 0xaa)) recovered_good++;
                        else wrong++;
                    }
                    rx++;
                } else {
                    if (b.errors || rx >= payload_len || b.value != (bytes[rx] ^ 0xaa)) errors++;
                    if (b.errors) {
                        had_error = true;
                    } else if (!had_error && (rx >= payload_len || b.value != (bytes[rx] ^ 0xaa))) {
                        wrong++;
                    }
                    rx++;
                }
            }
        }
    }

    if (record_enclosure) {
        if (!errors && rx == payload_len && max_pkt_dip >= 6 &&
            max_pkt_dip < local_enc.weak_dip_min) {
            local_enc.weak_dip_min = max_pkt_dip;
        }
        merge_enclosure(&local_enc);
    }
    unsigned total_err = c.check_no_false_only
        ? wrong
        : (c.min_recovery_rx > 0u
            ? (wrong + (recovered_good < c.min_recovery_rx ? c.min_recovery_rx - recovered_good : 0u))
            : (errors + (rx != payload_len ? (rx < payload_len ? payload_len - rx : rx - payload_len) : 0u)));
    return (RunOutcome){
        .errors = total_err,
        .wrong_silent = wrong,
        .reconfigures = reconfigures,
        .min_snr = min_snr
    };
}

static unsigned run_silicon(SiliconChannel c, unsigned payload_len,
                            double *min_snr_out, bool record_enclosure)
{
    RunOutcome r = run_silicon_full(c, payload_len, record_enclosure);
    if (min_snr_out) *min_snr_out = r.min_snr;
    return r.errors;
}

/* Helper for binary-search operating cliff measurements (4 phases x 48 bytes). */
static bool passes_4phase(SiliconChannel ch, unsigned len)
{
    for (unsigned p = 0; p < 4u; p++) {
        SiliconChannel run = ch;
        run.seed = 0x77112233u + p * 997u;
        if (run_silicon(run, len, NULL, false) != 0) return false;
    }
    return true;
}

static double search_min(SiliconChannel base, double lo, double hi, unsigned iters,
                         void (*set_val)(SiliconChannel *, double), unsigned len)
{
    SiliconChannel t = base;
    set_val(&t, hi);
    if (!passes_4phase(t, len)) return hi * 99.0; /* failed even at upper bound */
    for (unsigned i = 0; i < iters; i++) {
        double mid = 0.5 * (lo + hi);
        t = base; set_val(&t, mid);
        if (passes_4phase(t, len)) hi = mid; else lo = mid;
    }
    return hi;
}

static double search_max(SiliconChannel base, double lo, double hi, unsigned iters,
                         void (*set_val)(SiliconChannel *, double), unsigned len)
{
    SiliconChannel t = base;
    set_val(&t, lo);
    if (!passes_4phase(t, len)) return -1.0;
    for (unsigned i = 0; i < iters; i++) {
        double mid = 0.5 * (lo + hi);
        t = base; set_val(&t, mid);
        if (passes_4phase(t, len)) lo = mid; else hi = mid;
    }
    return lo;
}

static void set_sig(SiliconChannel *c, double v) { c->signal = v; }
static void set_amb(SiliconChannel *c, double v) { c->ambient = v; }
static void set_noise(SiliconChannel *c, double v) { c->poll_noise_rms = v; }
static void set_pwm(SiliconChannel *c, double v) { c->pwm_ua = v; }
static void set_cap(SiliconChannel *c, double v) { c->capacitance = v; }
static void set_jit(SiliconChannel *c, double v) { c->edge_jitter_cycles = v; }
static void set_wid(SiliconChannel *c, double v) { c->width = v; }
static void set_baud_lo(SiliconChannel *c, double pct) { c->bit = 2083.333 * (1.0 - pct / 100.0); }
static void set_baud_hi(SiliconChannel *c, double pct) { c->bit = 2083.333 * (1.0 + pct / 100.0); }

static unsigned print_cliff_table(SiliconChannel base)
{
    printf("=== Operating Cliff & Margin Table (4-phase 48B 100%% decode, real 8-sample async) ===\n");
    SiliconChannel ch;
    unsigned fails = 0;

    ch = base; ch.ambient = 0.1;
    double sig_dark = search_min(ch, 1.0, 25.0, 10, set_sig, 48);
    ch = base; ch.ambient = 1.5;
    double sig_room = search_min(ch, 1.0, 25.0, 10, set_sig, 48);
    ch = base; ch.ambient = 1.5; ch.trip = 0.825;
    double sig_lowtrip = search_min(ch, 1.0, 40.0, 10, set_sig, 48);
    ch = base; ch.capacitance = 50.0; ch.resistance = 80.0; ch.trip = 1.10; ch.ambient = 1.5;
    double sig_slow = search_min(ch, 1.0, 60.0, 10, set_sig, 48);
    ch = base; ch.capacitance = 80.0; ch.resistance = 60.0; ch.trip = 1.20; ch.ambient = 1.5;
    double sig_highc = search_min(ch, 1.0, 100.0, 10, set_sig, 48);
    ch = base; ch.ambient = 20.0; ch.flicker_pp_ua = 20.0;
    double sig_flicker = search_min(ch, 2.0, 120.0, 10, set_sig, 48);
    ch = base; ch.ambient = 1.5; ch.trip = 2.40;
    double sig_hightrip = search_min(ch, 1.0, 40.0, 10, set_sig, 48);
    ch = base; ch.ambient = 120.0;
    double sig_day = search_min(ch, 5.0, 200.0, 10, set_sig, 48);
    printf("  I_sig_min (uA): dark=%.2f  room=%.2f  lowTrip(0.825V)=%.2f  highTrip(2.40V)=%.2f  slowPad(50pF/80k/1.1V)=%.2f  highC(80pF/60k/1.2V)=%.2f  20uA+20pp120Hz=%.2f  day120uA=%.2f\n",
           sig_dark, sig_room, sig_lowtrip, sig_hightrip, sig_slow, sig_highc, sig_flicker, sig_day);

    ch = base; ch.signal = 60.0;
    double amb_60 = search_max(ch, 1.0, 400.0, 10, set_amb, 48);
    ch = base; ch.signal = 200.0;
    double amb_200 = search_max(ch, 1.0, 600.0, 10, set_amb, 48);
    ch = base; ch.signal = 10.0;
    double nv_10 = search_max(ch, 0.0, 0.030, 10, set_noise, 48) * 1000.0;
    ch = base; ch.signal = 28.5;
    double nv_28 = search_max(ch, 0.0, 0.060, 10, set_noise, 48) * 1000.0;
    printf("  I_amb_max (uA): @60uA=%.1f  @200uA=%.1f  |  V_noise_rms_max (mV): @10uA=%.2f  @28.5uA=%.2f\n",
           amb_60, amb_200, nv_10, nv_28);

    ch = base; ch.signal = 28.5; ch.pwm_hz = 1000.0; ch.pwm_duty = 0.25;
    double pwm_1k = search_max(ch, 0.0, 30.0, 10, set_pwm, 48);
    ch = base; ch.signal = 28.5; ch.pwm_hz = 1000.0; ch.pwm_duty = 0.80;
    double pwm_1k_80 = search_max(ch, 0.0, 30.0, 10, set_pwm, 48);
    ch = base; ch.signal = 28.5; ch.pwm_hz = 10000.0; ch.pwm_duty = 0.25;
    double pwm_10k = search_max(ch, 0.0, 30.0, 10, set_pwm, 48);
    ch = base; ch.signal = 28.5; ch.resistance = 80.0; ch.trip = 1.00; ch.nmos_pulldown = false;
    double cmax_lin = search_max(ch, 15.0, 120.0, 10, set_cap, 48);
    ch.nmos_pulldown = true;
    double cmax_nmos = search_max(ch, 15.0, 140.0, 10, set_cap, 48);
    printf("  PWM_max (uA,@28.5uA): 1kHz(25%%)=%.2f  1kHz(80%%)=%.2f  10kHz(25%%)=%.2f  |  C_max (pF,@80k,1.0V): linearRC=%.1f  NMOS=%.1f\n",
           pwm_1k, pwm_1k_80, pwm_10k, cmax_lin, cmax_nmos);

    ch = base; ch.signal = 28.5; ch.bit = 2117.0;
    double jit_max = search_max(ch, 0.0, 140.0, 10, set_jit, 48);
    ch = base; ch.signal = 28.5;
    double w_min_unsat = search_min(ch, 100.0, 390.0, 9, set_wid, 48);
    double w_max_unsat = search_max(ch, 390.0, 1400.0, 9, set_wid, 48);
    ch = base; ch.signal = 500.0; ch.tail1 = 0.17; ch.tau1 = 300.0;
    double w_max_sat = search_max(ch, 390.0, 1400.0, 9, set_wid, 48);
    printf("  Edge_jitter_max (+/-cyc @+1.6%%): %.1f (%.0f ns)  |  Width_window (cyc): unsat=[%.0f..%.0f]  sat500uA_max=%.0f\n",
           jit_max, jit_max * (1000.0 / 240.0), w_min_unsat, w_max_unsat, w_max_sat);

    ch = base; ch.signal = 28.5; ch.payload_mode = PAYLOAD_0X55;
    double b55_lo = search_max(ch, 0.0, 5.0, 9, set_baud_lo, 48);
    double b55_hi = search_max(ch, 0.0, 5.0, 9, set_baud_hi, 48);
    ch.payload_mode = PAYLOAD_0XAA;
    double baa_lo = search_max(ch, 0.0, 5.0, 9, set_baud_lo, 48);
    double baa_hi = search_max(ch, 0.0, 5.0, 9, set_baud_hi, 48);
    printf("  Baud_skew_max (%%): 0x55(wire FF)=[-%.2f%%, +%.2f%%]  0xAA(wire 00)=[-%.2f%%, +%.2f%%]\n",
           b55_lo, b55_hi, baa_lo, baa_hi);

    /* Hard operating-margin regression gates across real-world hardware corners. */
    #define CHECK_CLIFF(cond, msg, val) do { \
        if (!(cond)) { printf("CLIFF REGRESSION: %s (got %.2f)\n", (msg), (val)); fails++; } \
    } while (0)
    CHECK_CLIFF(sig_dark <= 3.5, "I_sig_min dark <= 3.5 uA", sig_dark);
    CHECK_CLIFF(sig_room <= 3.5, "I_sig_min room <= 3.5 uA", sig_room);
    CHECK_CLIFF(sig_lowtrip <= 4.0, "I_sig_min lowTrip(0.825V) <= 4.0 uA", sig_lowtrip);
    CHECK_CLIFF(sig_hightrip <= 4.5, "I_sig_min highTrip(2.40V) <= 4.5 uA", sig_hightrip);
    CHECK_CLIFF(sig_slow <= 2.5, "I_sig_min slowPad <= 2.5 uA", sig_slow);
    CHECK_CLIFF(sig_highc <= 3.0, "I_sig_min highC <= 3.0 uA", sig_highc);
    CHECK_CLIFF(sig_flicker <= 5.0, "I_sig_min 20uA+20pp120Hz <= 5.0 uA", sig_flicker);
    CHECK_CLIFF(sig_day <= 25.0, "I_sig_min day120uA <= 25.0 uA", sig_day);
    CHECK_CLIFF(amb_60 >= 180.0, "I_amb_max @60uA >= 180 uA", amb_60);
    CHECK_CLIFF(amb_200 >= 320.0, "I_amb_max @200uA >= 320 uA", amb_200);
    CHECK_CLIFF(nv_10 >= 20.0, "V_noise_rms_max @10uA >= 20 mV", nv_10);
    CHECK_CLIFF(nv_28 >= 45.0, "V_noise_rms_max @28.5uA >= 45 mV", nv_28);
    CHECK_CLIFF(pwm_1k >= 6.0, "PWM_max 1kHz(25%) >= 6.0 uA", pwm_1k);
    CHECK_CLIFF(pwm_1k_80 >= 5.0, "PWM_max 1kHz(80%) >= 5.0 uA", pwm_1k_80);
    CHECK_CLIFF(pwm_10k >= 6.0, "PWM_max 10kHz(25%) >= 6.0 uA", pwm_10k);
    CHECK_CLIFF(cmax_lin >= 54.0, "C_max linearRC >= 54 pF", cmax_lin);
    CHECK_CLIFF(cmax_nmos >= 71.0, "C_max NMOS >= 71 pF", cmax_nmos);
    CHECK_CLIFF(jit_max >= 110.0, "Edge_jitter_max >= 110 cyc", jit_max);
    /* With real 8-sample async batching + memw-fenced recharge + bus stall,
     * the worst-case blind recharge window is ~147 cyc (612 ns); 165 cyc (688 ns)
     * is < 0.5x the IrDA 1.41 us (338 cyc) minimum pulse width. */
    CHECK_CLIFF(w_min_unsat <= 165.0, "Width_min unsat <= 165 cyc", w_min_unsat);
    CHECK_CLIFF(w_max_unsat >= 1200.0, "Width_max unsat >= 1200 cyc", w_max_unsat);
    CHECK_CLIFF(w_max_sat >= 1200.0, "Width_max sat500uA >= 1200 cyc", w_max_sat);
    CHECK_CLIFF(b55_lo >= 3.5 && b55_hi >= 3.5, "Baud_skew 0x55 >= +/-3.5%", fmin(b55_lo, b55_hi));
    CHECK_CLIFF(baa_lo >= 3.5 && baa_hi >= 3.5, "Baud_skew 0xAA >= +/-3.5%", fmin(baa_lo, baa_hi));
    #undef CHECK_CLIFF
    return fails;
}

typedef struct {
    SiliconChannel ch;
    unsigned payload_len;
    bool check_cliff;
    bool record_enclosure;
    char label[128];
    unsigned err;
    unsigned cliff_kind;
    unsigned reconfigures;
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
            j->cliff_kind = channel_beyond_physical_cliff(j->ch);
            if (j->cliff_kind == 1) {
                /* Saturation/aliasing cliff: must produce zero silent corrupted bytes. */
                j->ch.check_no_false_only = true;
            } else if (j->cliff_kind == 2) {
                /* Sub-noise weak-SNR cliff: NEVER skip! Run the exact same noisy
                 * channel quiet (signal=0) and assert strictly zero false bytes. */
                j->ch.signal = 0.0;
                j->ch.check_no_false_only = true;
            }
        }
        RunOutcome r = run_silicon_full(j->ch, j->payload_len, j->record_enclosure);
        j->err = r.errors;
        j->reconfigures = r.reconfigures;
        j->min_snr = r.min_snr;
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

static unsigned run_falsifier_mode(const char *mode_name, SiliconChannel base, bool weak_mode,
                                   unsigned mu, unsigned lambda, unsigned gens, unsigned fseed,
                                   unsigned *evals_out, unsigned *cliff_out, unsigned *cliff_false_out)
{
    typedef struct { double g[16]; double score; unsigned err; } Candidate;
    Candidate *pop = calloc(mu + lambda, sizeof(*pop));
    SweepJob *gen_jobs = calloc(mu + lambda, sizeof(*gen_jobs));
    if (!pop || !gen_jobs) abort();
    unsigned evals = 0, hits = 0, cliffs = 0, cliff_false = 0;

    for (unsigned i = 0; i < mu; i++) {
        for (unsigned j = 0; j < 16; j++) pop[i].g[j] = frand_u(&fseed);
        pop[i].score = -1.0; pop[i].err = 0;
    }
    for (unsigned gen = 0; gen < gens; gen++) {
        unsigned start_idx = gen == 0 ? 0 : mu;
        unsigned total = gen == 0 ? mu : mu + lambda;
        unsigned batch = total - start_idx;
        double sigma = 0.28 * (1.0 - 0.65 * ((double)gen / (double)gens));
        for (unsigned bi = 0; bi < batch; bi++) {
            unsigned i = start_idx + bi;
            if (gen > 0) {
                unsigned parent = i % mu;
                for (unsigned j = 0; j < 16; j++) {
                    double r1 = frand_u(&fseed);
                    double r2 = frand_u(&fseed);
                    double v = pop[parent].g[j] + (r1 - r2) * sigma;
                    if (v < 0.0) v = 0.0;
                    if (v > 1.0) v = 1.0;
                    pop[i].g[j] = v;
                }
            }
            const double *g = pop[i].g;
            unsigned ev_id = evals + bi;
            SiliconChannel ev = base;
            ev.nmos_pulldown = (ev_id & 1u) != 0;
            if (weak_mode) {
                /* Weak-link specialist: 3.5..25 uA across realistic room/dark/low-trip/slow-pad. */
                ev.capacitance = 10.0 + g[0] * 45.0;          // 10..55 pF
                ev.resistance = 28.0 + g[1] * 57.0;           // 28..85 kOhm
                ev.trip = 0.825 + g[2] * 1.225;               // 0.825..2.05 V (full ESP32-S3 spec)
                ev.use_startup_ambient = true;
                ev.startup_ambient = 0.1 * pow(200.0, g[3]);  // 0.1..20 uA
                ev.ambient = 0.1 * pow(200.0, g[4]);          // 0.1..20 uA
                ev.ambient_grace_ms = 0.25 + g[13] * 5.75;    // 0.25..6.0 ms pre-packet transition
                ev.signal = 3.5 * pow(7.2, g[5]);             // 3.5..25.2 uA
                ev.width = 338.0 + g[6] * 260.0;              // 1.41..2.49 us
                ev.bit = 2050.0 + g[7] * 67.0;                // +/-1.6%
                ev.poll_noise_rms = g[8] * 0.0025;            // 0..2.5 mVrms
                ev.pfm_spike_v = g[9] * 0.025;                // 0..25 mV
                ev.post_tx_pfm_v = g[11] * 0.015;             // 0..15 mV
                ev.contact_ohm = g[10] * 300.0;               // 0..300 ohm
                ev.edge_jitter_cycles = 24.0 + g[12] * 36.0;  // +/-24..60 cyc (IrDA 1.2 SIR)
                ev.payload_mode = (unsigned)(g[14] * 4.0) % 4u;
                ev.inter_byte_gap_us = g[15] < 0.5 ? 0.0 : (g[15] - 0.5) * 160.0; // 0..80 us
            } else {
                /* General datasheet envelope: full ESP32-S3 + BPV10NF + lighting + payloads. */
                ev.capacitance = 10.0 + g[0] * 70.0;          // 10..80 pF
                ev.resistance = 25.0 + g[1] * 65.0;           // 25..90 kOhm
                ev.trip = 0.825 + g[2] * 1.225;               // 0.825..2.05 V
                ev.use_startup_ambient = true;
                ev.startup_ambient = 0.1 * pow(1500.0, g[3]); // 0.1..150 uA
                ev.ambient = 0.1 * pow(1500.0, g[4]);         // 0.1..150 uA
                ev.ambient_grace_ms = 0.25 + g[13] * 7.75;    // 0.25..8.0 ms pre-packet transition
                ev.signal = 6.0 * pow(500.0, g[5]);           // 6..3000 uA
                ev.width = 300.0 + g[6] * 540.0;              // 1.25..3.50 us
                ev.bit = 2050.0 + g[7] * 67.0;                // +/-1.6%
                ev.poll_noise_rms = g[8] * 0.004;             // 0..4.0 mVrms
                ev.pfm_spike_v = g[9] * 0.040;                // 0..40 mV
                ev.post_tx_pfm_v = g[11] * 0.025;             // 0..25 mV
                ev.contact_ohm = g[10] * 450.0;               // 0..450 ohm
                ev.edge_jitter_cycles = 24.0 + g[12] * 36.0;  // +/-24..60 cyc
                ev.payload_mode = (unsigned)(g[14] * 4.0) % 4u;
                if (g[15] > 0.65) {
                    ev.pwm_hz = 1000.0 + (g[15] - 0.65) * 40000.0;
                    ev.pwm_ua = 1.0 + g[13] * 4.0;
                    ev.pwm_duty = 0.2 + g[14] * 0.6;
                } else if (g[15] > 0.35) {
                    ev.flicker_hz = (ev_id & 2u) ? 100.0 : 120.0;
                    ev.flicker_pp_ua = fmin(ev.ambient * 0.9, 30.0);
                }
                if (ev.signal >= 60.0) { ev.tail1 = 0.17; ev.tau1 = 300.0; }
                if (ev.signal >= 1000.0) { ev.tail2 = g[12] * 0.05; ev.tau2 = 1800.0; }
                if ((ev_id & 3u) == 0u) {
                    ev.self_tx_ua = 3000.0;
                    ev.self_tx_gap_us = 140.0 + g[12] * 120.0;
                    ev.tail1 = 0.17; ev.tau1 = 300.0;
                    if (ev.tail2 == 0.0) { ev.tail2 = 0.04; ev.tau2 = 1800.0; }
                }
            }
            ev.seed = (weak_mode ? 0x90000u : 0x50000u) + ev_id * 263u;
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
            cliffs += (j->cliff_kind != 0);
            evals++;
            pop[i].err = j->err;
            double margin_score = j->cliff_kind ? 0.0 : (1000.0 / (1.0 + fmax(0.0, j->min_snr)));
            pop[i].score = (double)j->err * 100000.0 + margin_score;
            if (j->err) {
                hits++;
                if (j->cliff_kind != 0) cliff_false++;
                if (hits <= 25u) {
                    printf("FALSIFIED[%s] eval %u (cliff=%u reconf=%u mode=%u): C=%.1f R=%.1f trip=%.3f amb=%.1f->%.1f(g=%.1fms) sig=%.1f w=%.0f bit=%.0f jit=%.0f nv=%.2fmV pfm=%.0fmV pwm=%.1fuA flk=%.1f err=%u\n",
                           mode_name, evals, j->cliff_kind, j->reconfigures, ev->payload_mode,
                           ev->capacitance, ev->resistance, ev->trip,
                           ev->startup_ambient, ev->ambient, ev->ambient_grace_ms,
                           ev->signal, ev->width, ev->bit, ev->edge_jitter_cycles,
                           ev->poll_noise_rms * 1000.0, ev->pfm_spike_v * 1000.0,
                           ev->pwm_ua, ev->flicker_pp_ua, j->err);
                }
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
    free(pop);
    free(gen_jobs);
    *evals_out = evals;
    *cliff_out = cliffs;
    *cliff_false_out = cliff_false;
    return hits;
}

/* First-principles 10,000-trial Monte Carlo verification of production
 * diode_bias_state() across 0..1400 uA, 100/120 Hz flicker, 0..450 ohm loose
 * contact, +/-35 mV ESP32-S3 ADC_ATTEN_DB_12 error, R_pu/R_pd 25..90 kOhm, and
 * V_F 0.40..0.70 V across temperature (-10..+70 C). */
static double solve_diode_node_v(double v_th, double r_th_k, double i_ph_ua,
                                 double r_contact_ohm, double vf_60ua,
                                 double nvt, bool reversed)
{
    /* Node equation on GPIO5:
     *   reversed (anode on GPIO5):   (v_th - v)/R_th + I_ph = I_D(v_j), v = v_j + I_net*R_c
     *   correct  (cathode on GPIO5): (v_th - v)/R_th - I_ph = -I_D(-v_j)
     * Solve via bisection on diode junction voltage v_j in [-0.9, 3.4] V (100% monotonic). */
    double i_s_ua = 60.0 * exp(-vf_60ua / nvt);
    double r_th = r_th_k * 1e3;
    double lo = -0.9, hi = 3.4;
    for (unsigned it = 0; it < 44u; it++) {
        double mid = 0.5 * (lo + hi);
        double i_d_ua;
        if (reversed) {
            /* Forward bias when mid > 0: I_D = 60*exp((mid - vf_60ua)/nvt) - I_s. */
            double dx = (mid - vf_60ua) / nvt;
            i_d_ua = dx > 16.0 ? 60.0 * exp(16.0) : (60.0 * exp(dx) - i_s_ua);
            double i_pin_ua = i_d_ua - i_ph_ua; /* net current flowing from GPIO5 into diode */
            double v_pin = mid + i_pin_ua * 1e-6 * r_contact_ohm;
            double f = (v_pin - v_th) / r_th * 1e6 + i_pin_ua; /* increasing in mid */
            if (f > 0.0) hi = mid; else lo = mid;
        } else {
            /* Correct (cathode on GPIO5): forward conducts only when mid < 0. */
            double dx = (-mid - vf_60ua) / nvt;
            i_d_ua = dx > 16.0 ? 60.0 * exp(16.0) : (60.0 * exp(dx) - i_s_ua);
            double i_pin_ua = i_ph_ua - i_d_ua; /* net current flowing from GPIO5 into diode */
            double v_pin = mid + i_pin_ua * 1e-6 * r_contact_ohm;
            double f = (v_pin - v_th) / r_th * 1e6 + i_pin_ua; /* increasing in mid */
            if (f > 0.0) hi = mid; else lo = mid;
        }
    }
    double vj = 0.5 * (lo + hi);
    double i_pin_ua;
    if (reversed) {
        double dx = (vj - vf_60ua) / nvt;
        double i_d_ua = dx > 16.0 ? 60.0 * exp(16.0) : (60.0 * exp(dx) - i_s_ua);
        i_pin_ua = i_d_ua - i_ph_ua;
    } else {
        double dx = (-vj - vf_60ua) / nvt;
        double i_d_ua = dx > 16.0 ? 60.0 * exp(16.0) : (60.0 * exp(dx) - i_s_ua);
        i_pin_ua = i_ph_ua - i_d_ua;
    }
    return vj + i_pin_ua * 1e-6 * r_contact_ohm;
}

static unsigned run_diode_bias_monte_carlo(void)
{
    unsigned seed = 0x517cc1b7u;
    unsigned false_rev = 0, missed_rev = 0;
    const unsigned TRIALS = 5000u;
    for (unsigned polarity = 0; polarity < 2u; polarity++) {
        bool reversed = (polarity == 1u);
        for (unsigned tr = 0; tr < TRIALS; tr++) {
            double u_regime = frand_u(&seed);
            double i_base;
            if (u_regime < 0.20) i_base = 0.0;
            else if (u_regime < 0.50) i_base = 0.1 * pow(200.0, frand_u(&seed));
            else i_base = 20.0 * pow(70.0, frand_u(&seed)); /* up to 1400 uA */

            double flk_hz = (tr & 1u) ? 100.0 : 120.0;
            double flk_depth = frand_u(&seed) < 0.5 ? 0.0 : frand_u(&seed) * 0.9;
            double flk_phase = frand_u(&seed);
            double r_base = 25.0 + frand_u(&seed) * 65.0;
            double r_pu = r_base * (0.90 + frand_u(&seed) * 0.20);
            double r_pd = r_base * (0.90 + frand_u(&seed) * 0.20);
            double r_contact = frand_u(&seed) * 450.0;
            double vf_60 = 0.40 + frand_u(&seed) * 0.30;
            double nvt = 0.026 + frand_u(&seed) * 0.022; /* n=1.0..1.85 */
            double vdd = 3.10 + frand_u(&seed) * 0.30;
            double adc_off_mv = (frand_u(&seed) * 2.0 - 1.0) * 35.0;

            double t_us = 0.0;
            DiodeBiasWindow windows[3] = {0};
            for (unsigned sweep = 0; sweep < 3u; sweep++) {
                for (unsigned step = 0; step < 3u; step++) {
                    unsigned bias = (sweep & 1u) ? (2u - step) : step;
                    double v_th, r_th;
                    if (bias == 0u) { v_th = vdd; r_th = r_pu; }
                    else if (bias == 1u) { v_th = vdd * r_pd / (r_pu + r_pd); r_th = (r_pu * r_pd) / (r_pu + r_pd); }
                    else { v_th = 0.0; r_th = r_pd; }
                    t_us += 300.0;
                    int sum = 0;
                    for (unsigned s = 0; s < 8u; s++) {
                        double i_ph = i_base * (1.0 + flk_depth * fast_sin_turns(t_us * 1e-6 * flk_hz + flk_phase));
                        if (i_ph < 0.0) i_ph = 0.0;
                        double v_node = solve_diode_node_v(v_th, r_th, i_ph, r_contact, vf_60, nvt, reversed);
                        /* ESP32-S3 SAR ADC clamps negative inputs at 0 mV before curve-fit offset. */
                        double mv = (v_node > 0.0 ? v_node * 1000.0 : 0.0) + adc_off_mv + (frand_u(&seed) * 2.0 - 1.0) * 5.0;
                        sum += (int)llround(mv);
                        t_us += 31.0;
                    }
                    int val = sum / 8;
                    if (bias == 0u) windows[sweep].up = val;
                    else if (bias == 1u) windows[sweep].both = val;
                    else windows[sweep].down = val;
                }
            }
            DiodeIcon res = diode_bias_state(windows);
            if (!reversed && res == DIODE_REVERSED) {
                if (false_rev < 3u) {
                    printf("DIODE MC FALSE REVERSAL: I=%.1fuA flk=%.0f%% Rpu=%.1f Rpd=%.1f Rc=%.0f Vf=%.2f off=%.1fmV w0=(%d,%d,%d)\n",
                           i_base, flk_depth * 100.0, r_pu, r_pd, r_contact, vf_60, adc_off_mv,
                           windows[0].up, windows[0].both, windows[0].down);
                }
                false_rev++;
            } else if (reversed && res != DIODE_REVERSED) {
                if (missed_rev < 3u) {
                    printf("DIODE MC MISSED REVERSAL: I=%.1fuA flk=%.0f%% Rpu=%.1f Rpd=%.1f Rc=%.0f Vf=%.2f off=%.1fmV w0=(%d,%d,%d) w1=(%d,%d,%d) w2=(%d,%d,%d)\n",
                           i_base, flk_depth * 100.0, r_pu, r_pd, r_contact, vf_60, adc_off_mv,
                           windows[0].up, windows[0].both, windows[0].down,
                           windows[1].up, windows[1].both, windows[1].down,
                           windows[2].up, windows[2].both, windows[2].down);
                }
                missed_rev++;
            }
        }
    }
    printf("diode_bias_state Monte Carlo: %u trials (%u correct, %u reversed), %u false_rev, %u missed_rev\n",
           TRIALS * 2u, TRIALS, TRIALS, false_rev, missed_rev);
    return false_rev + missed_rev;
}

int main(void)
{
    init_luts();
    const SiliconChannel base = {
        .capacitance = 19, .resistance = 45, .trip = 1.55,
        .ambient = 1.5, .signal = 28.5, .bit = 2083, .width = 390,
        .edge_jitter_cycles = 24.0, .pwm_duty = 0.5, .ambient_grace_ms = 8.0,
        .immediate_rearm_sample = -1,
        .bursty_stalls = true, .nmos_pulldown = true
    };

    unsigned cliff_failures = print_cliff_table(base);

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

    // 2. Weak sensitivity phase sweep across 128 phases.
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

    // 4. Baud skew (+/-1.6%) x optical pulse widths (1.25..3.00 us).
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

    // 5. 1..20 kHz PWM-dimmed room LED / monitor lighting (incl. asymmetric duty).
    const double pwm_freqs[] = {1000, 4000, 10000, 20000}, pwm_amps[] = {0.5, 1.5, 4.0};
    for (unsigned fi = 0; fi < 4; fi++)
    for (unsigned ai = 0; ai < 3; ai++)
    for (unsigned si = 0; si < 3; si++) {
        SiliconChannel lit = base;
        lit.signal = (double[]){ai == 0 ? 6.0 : (ai == 1 ? 15.0 : 28.5), 28.5, 500.0}[si];
        lit.tail1 = si == 2 ? 0.17 : 0.0; lit.tau1 = 300.0;
        lit.pwm_hz = pwm_freqs[fi]; lit.pwm_ua = pwm_amps[ai];
        lit.pwm_duty = (double[]){0.20, 0.50, 0.80}[(fi + ai) % 3];
        lit.bit = (fi & 1) ? 2117.0 : 2050.0;
        lit.seed = 0xa54ff53au + njobs * 29u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "pwm %.0fHz %.1fuA d=%.0f%% sig=%.1f",
                 lit.pwm_hz, lit.pwm_ua, lit.pwm_duty * 100.0, lit.signal);
        jobs[njobs].ch = lit; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 6. Full ESP32-S3 datasheet silicon corners (C=10..70pF x R=25..90k x V_trip=0.825..2.0V).
    const double corner_c[] = {10, 19, 45, 70};
    const double corner_r[] = {25, 45, 90};
    const double corner_t[] = {0.825, 1.55, 2.0};
    for (unsigned ci = 0; ci < 4; ci++)
    for (unsigned ri = 0; ri < 3; ri++)
    for (unsigned ti = 0; ti < 3; ti++)
    for (unsigned si = 0; si < 2; si++) {
        SiliconChannel corner = base;
        corner.capacitance = corner_c[ci];
        corner.resistance = corner_r[ri];
        corner.trip = corner_t[ti];
        corner.signal = si == 0 ? 10.0 : 28.5;
        corner.bit = (ci ^ ri ^ ti) & 1 ? 2117.0 : 2050.0;
        corner.nmos_pulldown = ((ci + ri) & 1) == 0;
        corner.poll_noise_rms = 0.001;
        corner.seed = 0x510e527fu + njobs * 31u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "datasheet corner C=%.0f R=%.0f trip=%.3f nmos=%u sig=%.1f",
                 corner.capacitance, corner.resistance, corner.trip, corner.nmos_pulldown, corner.signal);
        jobs[njobs].ch = corner; jobs[njobs].payload_len = PAYLOAD;
        jobs[njobs].check_cliff = true; njobs++;
    }

    // 7. Buck/boost + PWM-backlight + dirty USB charger supply-rail ripple.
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

    // 8. Targeted silicon-rough adversarial torture scenarios.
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

    // 8a. Adversarial payloads (0x55 wire FF, 0xAA wire 00, alternating) x +/-1.6% baud x slow/highC pads.
    const unsigned adv_modes[] = {PAYLOAD_0X55, PAYLOAD_0XAA, PAYLOAD_ALT};
    const char *mode_names[] = {"0x55(FF)", "0xAA(00)", "alt"};
    for (unsigned mi = 0; mi < 3; mi++)
    for (unsigned bi = 0; bi < 2; bi++)
    for (unsigned pi = 0; pi < 3; pi++) {
        SiliconChannel p = base;
        p.payload_mode = adv_modes[mi];
        p.bit = bi == 0 ? 2050.0 : 2117.0;
        if (pi == 1) { p.capacitance = 50.0; p.resistance = 80.0; p.trip = 1.10; p.signal = 28.5; }
        else if (pi == 2) { p.capacitance = 65.0; p.resistance = 80.0; p.trip = 1.00; p.nmos_pulldown = false; p.signal = 40.0; }
        else { p.signal = 500.0; p.tail1 = 0.17; p.tau1 = 300.0; }
        p.poll_noise_rms = 0.002;
        p.seed = 0x8100u + mi * 100u + bi * 30u + pi * 7u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "payload %s bit=%.0f pad=%u", mode_names[mi], p.bit, pi);
        jobs[njobs].ch = p; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 8b. Immediate reply on sample 0, 1, 2 after rearm() (exposes rearm_recovery swallow!).
    for (unsigned samp = 0; samp < 3; samp++)
    for (unsigned si = 0; si < 3; si++) {
        SiliconChannel imm = base;
        imm.immediate_rearm_sample = (int)samp;
        imm.signal = (double[]){6.0, 28.5, 500.0}[si];
        if (si == 2) { imm.tail1 = 0.17; imm.tau1 = 300.0; }
        imm.seed = 0x8200u + samp * 31u + si * 7u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "immediate-after-rearm sample=%u sig=%.1f", samp, imm.signal);
        jobs[njobs].ch = imm; jobs[njobs].payload_len = 16; njobs++;
    }

    // 8c. Large 100/120 Hz lighting flicker crossing 620..960 cycle live-reconfigure band.
    for (unsigned fi = 0; fi < 2; fi++)
    for (unsigned ai = 0; ai < 3; ai++)
    for (unsigned t = 0; t < 2; t++) {
        SiliconChannel flk = base;
        flk.flicker_hz = fi == 0 ? 100.0 : 120.0;
        flk.ambient = (double[]){15.0, 25.0, 35.0}[ai];
        flk.flicker_pp_ua = (double[]){16.0, 30.0, 46.0}[ai];
        flk.signal = 40.0;
        flk.capacitance = 35.0; flk.resistance = 60.0;
        flk.poll_noise_rms = 0.002;
        flk.seed = 0x8300u + fi * 100u + ai * 20u + t * 7u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "flicker %.0fHz amb=%.0f pp=%.0fuA t=%u", flk.flicker_hz, flk.ambient, flk.flicker_pp_ua, t);
        jobs[njobs].ch = flk; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 8d. Non-stationary noise lull (startup noisy -> 50 ms quiet lull -> PFM bursts return during traffic).
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel lull = base;
        lull.signal = 12.0;
        lull.poll_noise_rms = 0.003;
        lull.pfm_spike_v = 0.035;
        lull.lull_ms = 50.0;
        lull.seed = 0x8400u + t * 59u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "nonstationary-lull-50ms t=%u", t);
        jobs[njobs].ch = lull; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 8e. IrDA 1.2 SIR +/-60 cycle (+/-250 ns) edge jitter across +/-1.6% baud.
    for (unsigned bi = 0; bi < 3; bi++)
    for (unsigned si = 0; si < 2; si++) {
        SiliconChannel ej = base;
        ej.edge_jitter_cycles = 60.0;
        ej.bit = bauds[bi];
        ej.signal = si == 0 ? 28.5 : 500.0;
        if (si == 1) { ej.tail1 = 0.17; ej.tau1 = 300.0; }
        ej.poll_noise_rms = 0.0015;
        ej.seed = 0x8500u + bi * 23u + si * 7u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "irda-jitter-+/-60cyc bit=%.0f sig=%.1f", ej.bit, ej.signal);
        jobs[njobs].ch = ej; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 8f. Inter-byte pauses (DS AUXSPI / H8 SCI3 gaps: 10, 40, 100 us).
    const double gaps_us[] = {10.0, 40.0, 100.0};
    for (unsigned gi = 0; gi < 3; gi++)
    for (unsigned si = 0; si < 2; si++) {
        SiliconChannel gp = base;
        gp.inter_byte_gap_us = gaps_us[gi];
        gp.signal = si == 0 ? 10.0 : 500.0;
        if (si == 1) { gp.tail1 = 0.17; gp.tau1 = 300.0; }
        gp.bit = si == 0 ? 2050.0 : 2117.0;
        gp.seed = 0x8600u + gi * 31u + si * 7u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "inter-byte-gap %.0fus sig=%.1f", gp.inter_byte_gap_us, gp.signal);
        jobs[njobs].ch = gp; jobs[njobs].payload_len = 48; njobs++;
    }

    // 8g. Dirty USB charger noise (6-8 mVrms + 45 mV PFM).
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel usb = base;
        usb.signal = t < 2 ? 28.5 : 100.0;
        usb.poll_noise_rms = 0.006 + (t & 1) * 0.002;
        usb.pfm_spike_v = 0.045;
        usb.ripple_v = 0.030;
        usb.seed = 0x8700u + t * 47u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "dirty-usb-charger %.0fmVrms sig=%.1f", usb.poll_noise_rms * 1000.0, usb.signal);
        jobs[njobs].ch = usb; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 8h. Aim/ambient transitions (both 8 ms and tight 1 ms / 0 ms grace).
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel a = base;
        a.capacitance = 50; a.resistance = 80; a.trip = 1.2;
        a.use_startup_ambient = true; a.startup_ambient = 0.1; a.ambient = 15.0; a.signal = 10.0;
        a.ambient_grace_ms = t < 2 ? 8.0 : 1.0;
        a.poll_noise_rms = 0.002; a.pfm_spike_v = 0.020; a.seed = 0x2000u + t * 131u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "aim dark->room SlowPad g=%.0fms t=%u", a.ambient_grace_ms, t);
        jobs[njobs].ch = a; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel b = base;
        b.capacitance = 50; b.resistance = 80; b.trip = 1.15;
        b.use_startup_ambient = true; b.startup_ambient = 35.0; b.ambient = 0.1; b.signal = 28.5;
        b.ambient_grace_ms = t < 2 ? 8.0 : 1.0;
        b.poll_noise_rms = 0.002; b.pfm_spike_v = 0.020; b.seed = 0x2100u + t * 131u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "aim lamp->dark SlowPad g=%.0fms t=%u", b.ambient_grace_ms, t);
        jobs[njobs].ch = b; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel d = base;
        d.use_startup_ambient = true; d.startup_ambient = 35.0; d.ambient = 0.5; d.signal = 5.5;
        d.ambient_grace_ms = t < 2 ? 8.0 : 1.0;
        d.poll_noise_rms = 0.002; d.pfm_spike_v = 0.020; d.seed = 0x2200u + t * 131u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "aim lamp->shadow NomPad g=%.0fms t=%u", d.ambient_grace_ms, t);
        jobs[njobs].ch = d; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }
    /* Explicit 0.0 ms instantaneous ambient teleport into dense 0xAA (wire 0x00)
     * close-range flashes: proves acquire_background() never livelocks and emits
     * zero silent corrupted bytes while recovering the burst. */
    const struct { double sa, a, sig; } teleports[4] = {
        {0.1, 50.0, 2000.0},
        {0.1, 150.0, 3000.0},
        {0.1, 120.0, 1800.0},
        {150.0, 0.1, 1800.0},
    };
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel tp = base;
        tp.use_startup_ambient = true;
        tp.startup_ambient = teleports[t].sa;
        tp.ambient = teleports[t].a;
        tp.ambient_grace_ms = 0.0;
        tp.signal = teleports[t].sig;
        tp.tail1 = 0.17; tp.tau1 = 300.0;
        tp.payload_mode = PAYLOAD_0XAA;
        tp.min_recovery_rx = 32;
        tp.poll_noise_rms = 0.002; tp.pfm_spike_v = 0.025;
        tp.seed = 0x2300u + t * 137u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "teleport-0ms %.1f->%.1fuA 0xAA %.0fuA", tp.startup_ambient, tp.ambient, tp.signal);
        jobs[njobs].ch = tp; jobs[njobs].payload_len = 48; njobs++;
    }

    // 8i. Existing hard electrical / optical torture cases + beyond-cliff sunlight safety.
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
        sun.ambient = (double[]){500.0, 1000.0, 1500.0, 500.0}[t];
        sun.signal = t == 3 ? 0.5 : 60.0;
        sun.check_no_false_only = true;
        sun.poll_noise_rms = 0.003; sun.pfm_spike_v = 0.035; sun.seed = 0x3600u + t * 157u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "beyond-cliff safety amb=%.0f sig=%.1f t=%u",
                 sun.ambient, sun.signal, t);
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

    // 8j. W1: Quiet startup calibration (cal_stalls=false) -> bursty runtime (run_stalls=true).
    const struct { double amb, sig; bool quiet_only; const char *name; } w1_cases[] = {
        {0.1,  4.0, false, "W1 quiet-cal->bursty-run dark 4uA"},
        {1.5,  5.0, false, "W1 quiet-cal->bursty-run room 5uA"},
        {15.0, 10.0, false, "W1 quiet-cal->bursty-run bright 10uA"},
        {25.0, 0.0, true,  "W1 quiet-cal->bursty-run quiet 25uA"},
    };
    for (unsigned i = 0; i < 4; i++) {
        for (unsigned t = 0; t < 2; t++) {
            SiliconChannel s = base;
            s.no_cal_stalls = true;
            s.ambient = w1_cases[i].amb;
            s.signal = w1_cases[i].sig;
            s.check_no_false_only = w1_cases[i].quiet_only;
            s.poll_noise_rms = 0.0015;
            s.seed = 0x9100u + i * 50u + t * 17u;
            snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "%s t=%u", w1_cases[i].name, t);
            jobs[njobs].ch = s; jobs[njobs].payload_len = PAYLOAD; njobs++;
        }
    }

    // 8k. W2: 1 kHz 80%-duty PWM lighting (6..12 uA).
    const struct { double pwm, sig; } w2_cases[] = {
        {4.0, 28.5}, {6.0, 28.5}, {8.0, 60.0}, {12.0, 60.0},
    };
    for (unsigned i = 0; i < 4; i++) {
        for (unsigned t = 0; t < 2; t++) {
            SiliconChannel s = base;
            s.pwm_hz = 1000.0; s.pwm_duty = 0.80; s.pwm_ua = w2_cases[i].pwm;
            s.signal = w2_cases[i].sig;
            s.poll_noise_rms = 0.0015;
            s.seed = 0x9200u + i * 50u + t * 19u;
            snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                     "W2 1kHz 80%%-duty PWM %.1fuA sig=%.1f t=%u", s.pwm_ua, s.signal, t);
            jobs[njobs].ch = s; jobs[njobs].payload_len = 64; njobs++;
        }
    }

    // 8l. Mid-packet ambient step (1.5->15uA, 1.5->40uA, 40->1.5uA): zero silent corruption + recovery.
    const struct { double sa, a, sig; } mid_steps[] = {
        {1.5, 15.0, 60.0}, {1.5, 40.0, 120.0}, {40.0, 1.5, 60.0},
    };
    for (unsigned i = 0; i < 3; i++) {
        for (unsigned m = 0; m < 2; m++) {
            SiliconChannel s = base;
            s.use_startup_ambient = true;
            s.mid_packet_step = true;
            s.startup_ambient = mid_steps[i].sa;
            s.ambient = mid_steps[i].a;
            s.signal = mid_steps[i].sig;
            s.payload_mode = m == 0 ? PAYLOAD_0XAA : PAYLOAD_0X55;
            s.min_recovery_rx = 48; /* out of 64 bytes: 32 before + 32 after step, 0 silent wrong */
            s.poll_noise_rms = 0.0015;
            s.seed = 0x9300u + i * 40u + m * 13u;
            snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                     "mid-packet-step %.1f->%.1fuA mode=%s", s.startup_ambient, s.ambient, m == 0 ? "0xAA" : "0x55");
            jobs[njobs].ch = s; jobs[njobs].payload_len = 64; njobs++;
        }
    }

    // 8m. W3: All-256-byte (0x00..0xFF) slow-pad silent-corruption sweep.
    const double w3_caps[] = {45.0, 50.0, 55.0, 60.0};
    for (unsigned ci = 0; ci < 4; ci++) {
        for (unsigned nmos = 0; nmos < 2; nmos++) {
            SiliconChannel s = base;
            s.capacitance = w3_caps[ci];
            s.resistance = 80.0;
            s.trip = (ci & 1u) ? 0.95 : 1.10;
            s.nmos_pulldown = (nmos == 1u);
            s.signal = 28.5;
            s.payload_mode = PAYLOAD_ALL256;
            s.poll_noise_rms = 0.0015;
            s.seed = 0x9400u + ci * 37u + nmos * 11u;
            snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                     "W3 all-256B C=%.0fpF R=80k trip=%.2f nmos=%u", s.capacitance, s.trip, nmos);
            jobs[njobs].ch = s; jobs[njobs].payload_len = 256;
            jobs[njobs].check_cliff = true; njobs++;
        }
    }

    // 8n. W4: 12 mA close-range Stick<->Stick self-TX + 30 us (7200-cyc) 940 nm bulk tail
    //     + -60 mV / 500 us VDD recovery ramp + 0 us immediate post-TX PFM -> 140 us DS reply.
    for (unsigned t = 0; t < 4; t++) {
        SiliconChannel s = base;
        s.signal = t < 2 ? 12.0 : 500.0;
        s.tail1 = 0.17; s.tau1 = 300.0;
        s.tail2 = 0.04; s.tau2 = 7200.0; /* 30 us 940 nm deep-bulk carrier tail */
        s.self_tx_ua = 12000.0;
        s.self_tx_gap_us = 140.0;
        s.post_tx_pfm_v = 0.020;
        s.post_tx_droop_v = 0.060;
        s.post_tx_droop_us = 500.0;
        s.poll_noise_rms = 0.002;
        s.seed = 0x9500u + t * 43u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "W4 12mA+30us-tail+-60mV-droop->140us sig=%.0f t=%u", s.signal, t);
        jobs[njobs].ch = s; jobs[njobs].payload_len = 48; njobs++;
    }

    // 8o. High V_trip (2.25..2.40 V) + Schmitt hysteresis (50..100 mV) + hot +65C/3.10V rail.
    const struct { double trip, hyst, vdd, sig; const char *name; } rail_cases[] = {
        {2.25, 0.08, 3.30, 10.0, "highTrip 2.25V+80mV-hyst 10uA"},
        {2.40, 0.10, 3.30, 15.0, "highTrip 2.40V+100mV-hyst 15uA"},
        {1.55, 0.08, 3.10, 10.0, "hot-rail 3.10V+80mV-hyst 10uA"},
        {2.25, 0.08, 3.10, 28.5, "hot-rail 3.10V+highTrip 28.5uA"},
    };
    for (unsigned i = 0; i < 4; i++) {
        SiliconChannel s = base;
        s.trip = rail_cases[i].trip; s.hyst_v = rail_cases[i].hyst;
        s.vdd_v = rail_cases[i].vdd; s.signal = rail_cases[i].sig;
        s.poll_noise_rms = 0.0025; s.pfm_spike_v = 0.020;
        s.seed = 0x9600u + i * 29u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label), "%s", rail_cases[i].name);
        jobs[njobs].ch = s; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 8p. Correlated AR(1) band-limited RC poll noise (rho = 0.70, 0.85).
    for (unsigned i = 0; i < 4; i++) {
        SiliconChannel s = base;
        s.poll_noise_rms = 0.003;
        s.poll_noise_rho = (i & 1u) ? 0.85 : 0.70;
        s.pfm_spike_v = 0.020;
        s.signal = i < 2 ? 8.0 : 28.5;
        s.seed = 0x9700u + i * 31u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "correlated-RC-noise rho=%.2f sig=%.1f", s.poll_noise_rho, s.signal);
        jobs[njobs].ch = s; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 8q. 40..100 kHz CFL electronic ballast optical interference (all above physical trough-split cliff).
    const struct { double hz, pp, sig; } cfl_cases[] = {
        {50000.0, 3.0, 15.0}, {50000.0, 4.0, 22.0}, {80000.0, 6.0, 28.5}, {100000.0, 8.0, 28.5},
    };
    for (unsigned i = 0; i < 4; i++) {
        SiliconChannel s = base;
        s.cfl_hz = cfl_cases[i].hz; s.cfl_pp_ua = cfl_cases[i].pp;
        s.signal = cfl_cases[i].sig;
        s.poll_noise_rms = 0.002;
        s.seed = 0x9800u + i * 41u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "CFL-ballast %.0fkHz %.1fuApp sig=%.1f", s.cfl_hz * 1e-3, s.cfl_pp_ua, s.signal);
        jobs[njobs].ch = s; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    // 8r. 38 kHz NEC TV remote bursts (0 false bytes during burst + clean decode 1 ms later).
    const double tv_amps[] = {50.0, 150.0, 300.0};
    for (unsigned i = 0; i < 3; i++) {
        SiliconChannel s = base;
        s.tv_remote_ua = tv_amps[i];
        s.signal = 28.5;
        s.poll_noise_rms = 0.002;
        s.seed = 0x9900u + i * 53u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "38kHz-NEC-TV-remote %.0fuA -> 1ms RX", s.tv_remote_ua);
        jobs[njobs].ch = s; jobs[njobs].payload_len = 48; njobs++;
    }

    // 8s. Apple Face ID / ToF 940 nm flood bursts (0 false bytes on quiet line + clean RX between bursts).
    const double fid_amps[] = {30.0, 100.0, 300.0};
    for (unsigned i = 0; i < 3; i++) {
        SiliconChannel sq = base;
        sq.faceid_ua = fid_amps[i]; sq.signal = 0.0; sq.check_no_false_only = true;
        sq.seed = 0x9a00u + i * 47u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "FaceID-940nm-quiet %.0fuA", sq.faceid_ua);
        jobs[njobs].ch = sq; jobs[njobs].payload_len = 48; njobs++;

        SiliconChannel sr = base;
        sr.faceid_ua = fid_amps[i]; sr.signal = 28.5;
        sr.seed = 0x9a80u + i * 47u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "FaceID-940nm-RX %.0fuA", sr.faceid_ua);
        jobs[njobs].ch = sr; jobs[njobs].payload_len = 48; njobs++;
    }

    // 8t. Substitute photodiodes: BPW34FA (75 pF) & VBP104FAS (100 ns = 24 cyc slow edge).
    for (unsigned i = 0; i < 3; i++) {
        SiliconChannel bpw = base;
        bpw.capacitance = 75.0; bpw.resistance = 45.0;
        bpw.signal = (double[]){10.0, 28.5, 500.0}[i];
        if (i == 2) { bpw.tail1 = 0.17; bpw.tau1 = 300.0; }
        bpw.poll_noise_rms = 0.002;
        bpw.seed = 0x9b00u + i * 31u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "substitute-BPW34FA-75pF sig=%.1f", bpw.signal);
        jobs[njobs].ch = bpw; jobs[njobs].payload_len = PAYLOAD; njobs++;

        SiliconChannel vbp = base;
        vbp.pulse_edge_cycles = 24.0; /* 100 ns rise/fall */
        vbp.signal = (double[]){6.0, 28.5, 500.0}[i];
        if (i == 2) { vbp.tail1 = 0.17; vbp.tau1 = 300.0; }
        vbp.poll_noise_rms = 0.002;
        vbp.seed = 0x9b80u + i * 31u;
        snprintf(jobs[njobs].label, sizeof(jobs[njobs].label),
                 "substitute-VBP104FAS-100ns sig=%.1f", vbp.signal);
        jobs[njobs].ch = vbp; jobs[njobs].payload_len = PAYLOAD; njobs++;
    }

    run_pool(jobs, njobs);

    unsigned cases = sweep_end, failures = 0, undecodable = 0;
    unsigned adv_cases = njobs - sweep_end, adv_failures = 0;
    for (unsigned i = 0; i < njobs; i++) {
        if (i < sweep_end) undecodable += (jobs[i].cliff_kind != 0);
        if (jobs[i].err) {
            printf("FAIL %s (cliff=%u reconf=%u) err=%u\n",
                   jobs[i].label, jobs[i].cliff_kind, jobs[i].reconfigures, jobs[i].err);
            if (i < sweep_end) failures++; else adv_failures++;
        }
    }
    free(jobs);

    // 9. Dual Un-Cheated Evolutionary Falsifiers (General Datasheet + Weak-Link Specialist).
    unsigned gen_evals = 0, gen_cliff = 0, gen_cliff_false = 0;
    unsigned weak_evals = 0, weak_cliff = 0, weak_cliff_false = 0;
    unsigned gen_hits = run_falsifier_mode("general", base, false, 10, 20, 13, 0xdeadbeefu,
                                           &gen_evals, &gen_cliff, &gen_cliff_false);
    unsigned weak_hits = run_falsifier_mode("weak", base, true, 8, 14, 11, 0xcafebabeu,
                                            &weak_evals, &weak_cliff, &weak_cliff_false);
    unsigned falsifier_cliff_false = gen_cliff_false + weak_cliff_false;

    printf("Unified SiliconChannel sweep: %u cases, %u failed (%u beyond physical cliff, all checked for zero silent false bytes)\n",
           cases, failures, undecodable);
    printf("Adversarial torture suite: %u cases, %u failed\n", adv_cases, adv_failures);
    printf("Evolutionary falsifiers: general=%u (%u beyond cliff, %u hits, %u silent_false), weak=%u (%u beyond cliff, %u hits, %u silent_false)\n",
           gen_evals, gen_cliff, gen_hits, gen_cliff_false,
           weak_evals, weak_cliff, weak_hits, weak_cliff_false);
    printf("ENCLOSURE quiet_span_max=%u bus_flt_spread=%u bus_gap_max=%u recovery_depth_max=%u weak_dip_min=%u\n",
           g_enclosure.quiet_span_max, g_enclosure.bus_flt_spread,
           g_enclosure.bus_gap_max, g_enclosure.recovery_depth_max,
           g_enclosure.weak_dip_min);
    unsigned diode_mc_failures = run_diode_bias_monte_carlo();
    /* Fail on any cliff regression, sweep/torture failure, silent false byte on
     * any beyond-cliff channel, diode polarity misclassification, or regression
     * in adversarial falsifier hit ceilings (baseline was 231 general / 42 weak). */
    if (cliff_failures || failures || adv_failures || falsifier_cliff_false ||
        diode_mc_failures || gen_hits > 16u || weak_hits > 4u) {
        return 1;
    }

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
