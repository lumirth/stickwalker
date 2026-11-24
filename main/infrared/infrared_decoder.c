#include "infrared_decoder.h"
#include "infrared.h"
#include <string.h>

#define CAPTURE_TIMESTAMP_TRAIL_CYCLES 4
// One duration cycle per 17 us follows lighting drift without following a
// minimum-width SIR flash. Circuit sweeps include 120 Hz ripple and shadows.
#define BACKGROUND_SCALE 4096
#define NOMINAL_INPUT_VARIATION (2u * INFRARED_INPUT_JITTER_CYCLES)
#define MAXIMUM_QUIET_VARIATION INFRARED_MAX_QUIET_VARIATION
#define LOOKAHEAD_CYCLES INFRARED_BIT_CYCLES
// Accept +/-1.6% peer UART clock error (beyond IrDA SIR's +/-0.87% and ceramic
// resonator tolerances) while staying well inside the half-bit symbol boundary.
#define MINIMUM_BIT_CYCLES 2050u
#define MAXIMUM_BIT_CYCLES 2117u
#define PULSE_SAMPLES INFRARED_PULSE_TRIM_SAMPLES
#define PULSE_GAP_CYCLES 14u
#define QUIET_WEAK_CANDIDATE 255u
#define LIVE_NOISE_WINDOWS 32u
#define REARM_RECOVERY_LIMIT 24u

static inline bool later(uint32_t first, uint32_t second)
{
    return (int32_t)(first - second) > 0;
}

void INFRARED_FAST_CODE infrared_decoder_init(InfraredDecoder *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
    // Allow for the synchronizer uncertainty at both ends of a comparison.
    decoder->jitter_allowance_q8 = NOMINAL_INPUT_VARIATION * 256u;
    decoder->floating_compensation_q8 = 256u;
    decoder->compensation_stale = true;
    decoder->quiet_window_valid = true;
}

typedef struct {
    unsigned span;
    uint16_t avg_pulled;
    uint16_t avg_flt;
    bool valid;
    bool untrimmed_quiet;
    int64_t pulled_count;
    int64_t var;
    int64_t cov;
} QuietWindowResult;

static inline uint16_t compute_ramp_cycles(uint32_t avg_pulled, uint32_t avg_flt,
                                           uint32_t alpha_q8)
{
    uint32_t ramp = avg_pulled + ((avg_flt * alpha_q8) >> 8);
    if (avg_flt && ramp < 64u) {
        ramp = 64u;
    }
    return ramp ? (uint16_t)ramp : 1u;
}

/* Shared 64-sample quiet-window analyzer used identically at startup and live:
 * trims isolated peer pulses from the floating-compensated noise span (matching
 * signal_upper_scaled so bus-stall floating slope never inflates jitter_allowance),
 * records effective ramp components, and fits within-window OLS slope. */
static QuietWindowResult INFRARED_FAST_CODE
analyze_quiet_window(const uint16_t sig[64],
                     const uint16_t dur[64],
                     const uint16_t flt[64],
                     const uint8_t gap[64],
                     uint32_t alpha_q8)
{
    QuietWindowResult res = {0};
    uint32_t lowest[PULSE_SAMPLES + 1];
    unsigned kept = 0;
    uint32_t highest_lower = 0;
    uint32_t pulled_sum = 0;
    uint32_t flt_sum = 0;
    unsigned least_flt = UINT16_MAX;

    for (unsigned i = 0; i < 64u; ++i) {
        uint16_t s = sig[i];
        uint16_t d = dur[i];
        uint8_t g = gap[i];
        uint16_t f = flt[i];
        if (!g || s <= g) {
            return res;
        }
        uint32_t lower = (uint32_t)s - g;
        if (lower > highest_lower) highest_lower = lower;
        pulled_sum += f ? (d > f ? (uint32_t)(d - f) : 0u) : d;
        flt_sum += f;
        if (f && f < least_flt) least_flt = f;
    }

    for (unsigned i = 0; i < 64u; ++i) {
        uint32_t comp_s = sig[i];
        unsigned f = flt[i];
        if (f > least_flt && alpha_q8) {
            unsigned extra = f - least_flt;
            if (dur[i] <= f + 10u && gap[i] > extra + 6u) {
                comp_s += extra;
            } else {
                comp_s += (extra * alpha_q8) >> 8;
            }
        }
        unsigned j = kept < PULSE_SAMPLES + 1u ? kept++ : PULSE_SAMPLES + 1u;
        for (; j && lowest[j - 1u] > comp_s; --j) {
            if (j <= PULSE_SAMPLES) lowest[j] = lowest[j - 1u];
        }
        if (j <= PULSE_SAMPLES) lowest[j] = comp_s;
    }

    // A peer flash shortens a few samples far below the rest. Smooth noise,
    // ripple and bus stalls keep the window's true minimum.
    uint32_t lowest_upper = lowest[PULSE_SAMPLES] - lowest[0] >= PULSE_GAP_CYCLES
        ? lowest[PULSE_SAMPLES] : lowest[0];
    res.span = highest_lower > lowest_upper ? highest_lower - lowest_upper : 0;
    res.avg_pulled = (uint16_t)(pulled_sum / 64u);
    res.avg_flt = (uint16_t)(flt_sum / 64u);
    res.valid = res.span <= MAXIMUM_QUIET_VARIATION;
    res.untrimmed_quiet = highest_lower <= lowest[0] + MAXIMUM_QUIET_VARIATION;

    if (res.untrimmed_quiet && res.valid) {
        /* First-difference OLS (df = flt[i] - flt[i-1], ds = sig[i] - sig[i-1]):
         * invariant to 120 Hz lighting ripple and fast ambient shadow ramps that
         * confound level-OLS when bus stalls start or end mid-window.
         * Bounded |dx|, |dy| <= 1536 across 64 samples stays well inside int32_t. */
        unsigned n = 0;
        int32_t dxx = 0, dxy = 0;
        bool prev_ok = false;
        int32_t prev_f = 0, prev_s = 0;
        for (unsigned i = 0; i < 64u; ++i) {
            unsigned f = flt[i];
            // Exclude floating samples and first-pulled-read floor samples across
            // all f (including least_flt) so right-censoring cannot bias slope to 0.
            bool ok = f && dur[i] > f + 10u;
            if (ok) {
                n++;
                if (prev_ok) {
                    int32_t dx = (int32_t)f - prev_f;
                    int32_t dy = (int32_t)sig[i] - prev_s;
                    dxx += dx * dx;
                    dxy -= dx * dy;
                }
                prev_f = (int32_t)f;
                prev_s = (int32_t)sig[i];
            }
            prev_ok = ok;
        }
        if (n >= 48u) {
            res.pulled_count = (int64_t)n;
            res.var = (int64_t)dxx;
            res.cov = (int64_t)dxy;
        }
    }
    return res;
}

static void INFRARED_FAST_CODE
record_quiet_stats(InfraredNoiseStats *stats, const QuietWindowResult *res)
{
    if (!res->valid) return;
    if (stats->spans[res->span] < UINT8_MAX) stats->spans[res->span]++;
    stats->windows++;
    stats->pulled_sum += res->avg_pulled;
    stats->flt_sum += res->avg_flt;
    if (res->untrimmed_quiet) {
        stats->pulled_samples += (uint32_t)res->pulled_count;
        stats->var_by_span[res->span] += res->var;
        stats->cov_by_span[res->span] += res->cov;
    }
}

static void INFRARED_FAST_CODE
commit_noise_stats(InfraredDecoder *decoder, const InfraredNoiseStats *stats,
                   bool startup)
{
    int64_t variance = 0, covariance = 0;
    for (unsigned span = 0; span <= MAXIMUM_QUIET_VARIATION; span++) {
        variance += stats->var_by_span[span];
        covariance += stats->cov_by_span[span];
    }
    unsigned cumulative = 0;
    for (unsigned span = 0; stats->windows && span <= MAXIMUM_QUIET_VARIATION; span++) {
        cumulative += stats->spans[span];
        if (cumulative * 4u < (unsigned)stats->windows * 3u) continue;
        unsigned variation = span + NOMINAL_INPUT_VARIATION;
        if (variation > MAXIMUM_QUIET_VARIATION) variation = MAXIMUM_QUIET_VARIATION;
        decoder->jitter_allowance_q8 = variation * 256u;
        int64_t min_var = (startup || decoder->compensation_stale) ? 800 : 3200;
        if (variance >= min_var && stats->pulled_samples >= 128u) {
            uint64_t corr = covariance > 0 ? (uint64_t)covariance * 256u / (uint64_t)variance : 0;
            uint32_t est = corr < 256u ? (uint32_t)corr : 256u;
            if (startup || decoder->compensation_stale) {
                decoder->floating_compensation_q8 = est;
            } else {
                decoder->floating_compensation_q8 =
                    (decoder->floating_compensation_q8 * 3u + est + 2u) / 4u;
            }
            decoder->compensation_stale = false;
        } else if (startup) {
            decoder->compensation_stale = true;
        }
        uint32_t avg_pulled = (uint32_t)(stats->pulled_sum / stats->windows);
        uint32_t avg_flt = (uint32_t)(stats->flt_sum / stats->windows);
        uint32_t alpha = decoder->compensation_stale ? 64u : decoder->floating_compensation_q8;
        decoder->noise_ramp_cycles = compute_ramp_cycles(avg_pulled, avg_flt, alpha);
        break;
    }
}

void infrared_decoder_measure_noise(InfraredDecoder *decoder,
                                    const InfraredObservation *observations, unsigned count)
{
    uint16_t sig[64], dur[64], flt[64];
    uint8_t gap[64];
    for (unsigned pass = 0; pass < 2u; ++pass) {
        InfraredNoiseStats stats;
        memset(&stats, 0, sizeof(stats));
        uint32_t alpha_q8 = (pass && !decoder->compensation_stale)
            ? decoder->floating_compensation_q8 : 0u;
        for (unsigned start = 0; start + 64u <= count; start += 64u) {
            bool ok = true;
            for (unsigned i = 0; i < 64u; ++i) {
                const InfraredObservation *s = &observations[start + i];
                if (s->flags || !s->sample_gap_cycles || s->signal_duration <= s->sample_gap_cycles ||
                    s->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                    ok = false;
                    break;
                }
                sig[i] = s->signal_duration;
                dur[i] = s->duration;
                flt[i] = s->floating_cycles;
                gap[i] = s->sample_gap_cycles;
            }
            if (!ok) continue;
            QuietWindowResult res = analyze_quiet_window(sig, dur, flt, gap, alpha_q8);
            record_quiet_stats(&stats, &res);
        }
        commit_noise_stats(decoder, &stats, true);
        if (decoder->compensation_stale || !decoder->floating_compensation_q8) {
            break;
        }
    }
}

// A delayed mux write integrates extra ambient current. Keep the raw lower
// bound and compensate the upper bound using the quiet-line slope in
// 1/BACKGROUND_SCALE-cycle units (avoiding integer ceiling bias on weak pulses).
static inline int32_t signal_upper_scaled(const InfraredDecoder *decoder,
                                          const InfraredObservation *observation)
{
    int32_t sig = (int32_t)observation->signal_duration;
    if (!observation->floating_cycles && !decoder->background_floating &&
        decoder->floating_nominal) {
        /* A floating crossing happened before pull-down enabled; any excess
         * past the nominal floating window end (fnom + 10) is a bus stall inside
         * the floating loop and must not hide the flash against a pulled baseline. */
        int32_t max_float = (int32_t)decoder->floating_nominal + 10;
        if (sig > max_float) {
            sig = max_float;
        }
    }
    int32_t base = (sig - CAPTURE_TIMESTAMP_TRAIL_CYCLES) * BACKGROUND_SCALE;
    if (observation->floating_cycles && decoder->background_floating) {
        /* A pulled sample stayed high through the entire floating phase, so it
         * is strictly darker than a floating background. Compare in raw duration
         * units across the floating->pulled transition to avoid the (fmin-fnom) step. */
        int32_t dur_scaled = ((int32_t)observation->duration - CAPTURE_TIMESTAMP_TRAIL_CYCLES) *
                             BACKGROUND_SCALE;
        return dur_scaled > base ? dur_scaled : base;
    }
    unsigned extra = observation->floating_cycles > decoder->floating_minimum
        ? observation->floating_cycles - decoder->floating_minimum : 0;
    if (!extra) {
        return base;
    }
    if (observation->sample_gap_cycles > extra + 6u &&
        decoder->background_ready &&
        decoder->background_lower <=
            (int32_t)((decoder->floating_nominal ? decoder->floating_nominal : decoder->floating_minimum) + 6u) *
                BACKGROUND_SCALE) {
        /* When bright ambient light already brings quiet crossings to the end
         * of the floating phase, a stalled mux write whose first pulled read is
         * already low only bounds the crossing at or before that read. */
        return base + (int32_t)extra * BACKGROUND_SCALE;
    }
    return base + (int32_t)(extra * decoder->floating_compensation_q8) * (BACKGROUND_SCALE / 256);
}

/* Voltage-noise timing jitter scales inversely with discharge slope dV/dt at
 * crossing: T_eff = duration while floating, or t_pull + alpha * t_float while
 * pulled. Scale the measured excess noise allowance across both pulled->floating
 * and bright->dim transitions before live windows finish converging. */
static inline uint32_t effective_allowance_q8(const InfraredDecoder *decoder)
{
    uint32_t allow = decoder->jitter_allowance_q8;
    if ((!decoder->background_ready && decoder->sample_count < 4u) ||
        !decoder->noise_ramp_cycles ||
        allow <= NOMINAL_INPUT_VARIATION * 256u) {
        return allow;
    }
    uint32_t bg = (uint32_t)(decoder->background_lower / BACKGROUND_SCALE) +
                  CAPTURE_TIMESTAMP_TRAIL_CYCLES;
    uint32_t base_flt = decoder->floating_nominal
        ? decoder->floating_nominal : decoder->floating_minimum;
    bool floating_ambient = !decoder->floating_minimum ||
        decoder->background_lower <= (int32_t)(base_flt + 6u) * BACKGROUND_SCALE;
    uint32_t cur_ramp;
    if (floating_ambient) {
        cur_ramp = bg;
    } else {
        uint32_t cur_pulled = bg > base_flt ? bg - base_flt : 0u;
        uint32_t alpha = decoder->compensation_stale ? 64u : decoder->floating_compensation_q8;
        cur_ramp = compute_ramp_cycles(cur_pulled, decoder->floating_minimum, alpha);
    }
    if (cur_ramp <= decoder->noise_ramp_cycles) {
        return allow;
    }
    uint32_t excess = allow - NOMINAL_INPUT_VARIATION * 256u;
    uint32_t scaled = NOMINAL_INPUT_VARIATION * 256u +
                      (uint32_t)(((uint64_t)excess * cur_ramp + decoder->noise_ramp_cycles - 1u) /
                                 decoder->noise_ramp_cycles);
    if (scaled > MAXIMUM_QUIET_VARIATION * 256u) {
        scaled = MAXIMUM_QUIET_VARIATION * 256u;
    }
    return scaled;
}

static void INFRARED_FAST_CODE reset_decoder(InfraredDecoder *decoder)
{
    uint32_t variation = decoder->jitter_allowance_q8;
    uint32_t floating = decoder->floating_minimum;
    uint16_t floating_nom = decoder->floating_nominal;
    uint32_t correction = decoder->floating_compensation_q8;
    uint16_t noise_ramp = decoder->noise_ramp_cycles;
    bool stale = decoder->compensation_stale;
    infrared_decoder_init(decoder);
    decoder->jitter_allowance_q8 = variation;
    decoder->floating_minimum = floating;
    decoder->floating_nominal = floating_nom;
    decoder->floating_compensation_q8 = correction;
    decoder->noise_ramp_cycles = noise_ramp;
    decoder->compensation_stale = stale;
}

void INFRARED_FAST_CODE infrared_decoder_rearm(InfraredDecoder *decoder)
{
    decoder->previous_end = 0;
    decoder->processed_cycle = 0;
    decoder->receiving_byte = false;
    decoder->byte_saturated = false;
    /* Any residual decaying diode tail right after a TX turn fades monotonically
     * for up to ~24 samples (~60 us). Quantized flat plateaus on that decay still
     * see depth grow by at most elapsed cycles (< BACKGROUND_SCALE/2) from backward
     * background propagation, whereas a real flash shortens signal_upper by >= 2
     * cycles; a quiet sample, rising peer flash, or expiry clears recovery. */
    decoder->recovering = false;
    decoder->recovering_count = 0;
    decoder->acquire_dips = 0;
    decoder->rearm_recovery = REARM_RECOVERY_LIMIT;
    decoder->framing_errors = 0;
    decoder->consecutive_lit = 0;
    decoder->previous_depth = 0;
    decoder->quiet_ready = false;
    decoder->pulse.active = false;
    decoder->delayed_head = 0;
    decoder->ready_count = 0;
    decoder->prior_count = 0;
    decoder->current_count = 0;
    decoder->quiet_window_samples = 0;
    decoder->quiet_window_valid = true;
    if (!decoder->background_ready) {
        decoder->sample_count = 0;
    }
}

static bool INFRARED_FAST_CODE __attribute__((noinline))
reject(InfraredDecoder *decoder, uint32_t cycle, uint8_t error, InfraredDecodedByte *byte)
{
    if (error == INFRARED_ERROR_FRAMING && decoder->receiving_byte &&
        !decoder->byte_saturated && decoder->zero_bits == 1u &&
        decoder->jitter_allowance_q8 < MAXIMUM_QUIET_VARIATION * 256u) {
        /* Repeated off-grid unsaturated false starts (e.g. supply PFM after a
         * dark->bright transition where startup measured 0 excess noise) starve
         * live quiet windows; step allowance up 1 cycle so quiet tracking unlocks. */
        decoder->jitter_allowance_q8 += 256u;
    }
    if (error == INFRARED_ERROR_FRAMING && decoder->consecutive_lit < 4u &&
        ++decoder->framing_errors < 2u) {
        /* Keep the calibrated background and lookahead queue intact on an
         * isolated framing error so there is no blind re-acquisition gap.
         * Continuously lit observations or back-to-back framing errors with no
         * intervening quiet sample indicate a stale background after a rapid
         * ambient jump and trigger a full reset. */
        decoder->receiving_byte = false;
        decoder->byte_saturated = false;
        decoder->recovering = false;
        decoder->recovering_count = 0;
        decoder->quiet_ready = false;
        decoder->pulse.active = false;
    } else {
        reset_decoder(decoder);
    }
    byte->completed_cycle = cycle;
    byte->value = 0;
    byte->errors = error;
    return true;
}

static void INFRARED_FAST_CODE reset_quiet_window(InfraredDecoder *decoder)
{
    decoder->quiet_window_samples = 0;
    decoder->quiet_window_valid = true;
}

/* Update the noise allowance and floating-phase slope during confirmed quiet
 * stretches using the same window analyzer as startup calibration. */
static void INFRARED_FAST_CODE track_quiet_noise(InfraredDecoder *decoder,
                                                 const InfraredObservation *sample)
{
    if (sample->flags || !sample->sample_gap_cycles ||
        sample->signal_duration <= sample->sample_gap_cycles ||
        sample->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
        decoder->quiet_window_valid = false;
    } else if (decoder->quiet_window_valid) {
        unsigned idx = decoder->quiet_window_samples;
        decoder->quiet_window_dur[idx] = sample->duration;
        decoder->quiet_window_flt[idx] = sample->floating_cycles;
        decoder->quiet_window_sig[idx] = sample->signal_duration;
        decoder->quiet_window_gap[idx] = sample->sample_gap_cycles;
    }
    if (++decoder->quiet_window_samples < 64u) {
        return;
    }
    if (decoder->quiet_window_valid) {
        uint32_t alpha_q8 = decoder->compensation_stale ? 0u : decoder->floating_compensation_q8;
        QuietWindowResult res = analyze_quiet_window(decoder->quiet_window_sig,
                                                     decoder->quiet_window_dur,
                                                     decoder->quiet_window_flt,
                                                     decoder->quiet_window_gap,
                                                     alpha_q8);
        record_quiet_stats(&decoder->live_noise, &res);
        if (res.untrimmed_quiet && res.valid) {
            uint32_t cur_alpha = decoder->compensation_stale ? 64u : decoder->floating_compensation_q8;
            uint16_t win_ramp = compute_ramp_cycles(res.avg_pulled, res.avg_flt, cur_alpha);
            if (decoder->noise_ramp_cycles) {
                unsigned diff = win_ramp > decoder->noise_ramp_cycles
                    ? win_ramp - decoder->noise_ramp_cycles
                    : decoder->noise_ramp_cycles - win_ramp;
                if (diff > 20u) {
                    decoder->compensation_stale = true;
                }
            }
            if (decoder->compensation_stale && res.pulled_count >= 32) {
                decoder->live_pulled_var += res.var;
                decoder->live_pulled_cov += res.cov;
                if (decoder->live_pulled_windows < 255u) {
                    decoder->live_pulled_windows++;
                }
                if (decoder->live_pulled_windows >= 4u && decoder->live_pulled_var >= 800) {
                    uint64_t corr = decoder->live_pulled_cov > 0
                        ? (uint64_t)decoder->live_pulled_cov * 256u /
                          (uint64_t)decoder->live_pulled_var : 0;
                    decoder->floating_compensation_q8 = corr < 256u ? (uint32_t)corr : 256u;
                    decoder->noise_ramp_cycles = compute_ramp_cycles(res.avg_pulled, res.avg_flt,
                                                                     decoder->floating_compensation_q8);
                    decoder->compensation_stale = false;
                    decoder->live_pulled_windows = 0;
                    decoder->live_pulled_var = 0;
                    decoder->live_pulled_cov = 0;
                    memset(&decoder->live_noise, 0, sizeof(decoder->live_noise));
                } else if (decoder->floating_minimum && decoder->background_ready) {
                    uint32_t base_flt = decoder->floating_nominal
                        ? decoder->floating_nominal : decoder->floating_minimum;
                    if (decoder->background_lower <= (int32_t)(base_flt + 24u) * BACKGROUND_SCALE) {
                        decoder->floating_compensation_q8 = 256u;
                    }
                }
            }
        }
        if (decoder->live_noise.windows >= LIVE_NOISE_WINDOWS) {
            commit_noise_stats(decoder, &decoder->live_noise, false);
            memset(&decoder->live_noise, 0, sizeof(decoder->live_noise));
            decoder->live_pulled_windows = 0;
            decoder->live_pulled_var = 0;
            decoder->live_pulled_cov = 0;
        }
    }
    reset_quiet_window(decoder);
}

/* Each illuminated observation bounds when its pulse could have begun.
 * Intersecting those intervals groups consecutive observations of one pulse.
 * The first pulse is the start bit; later pulses must fit a data-bit position
 * for a start time still possible at +/-1.6% serial-clock error. Optical edge
 * jitter expands each pulse's ideal UART onset separately from its width. */
static bool INFRARED_FAST_CODE finish_pulse(InfraredDecoder *decoder)
{
    const InfraredPulse *pulse = &decoder->pulse;
    uint32_t pulse_earliest = pulse->earliest - INFRARED_PULSE_JITTER_CYCLES;
    uint32_t pulse_latest = pulse->latest + INFRARED_PULSE_JITTER_CYCLES;
    if (!decoder->receiving_byte) {
        decoder->start_earliest = pulse_earliest;
        decoder->start_latest = pulse_latest;
        decoder->start_reference = pulse->earliest + (pulse->latest - pulse->earliest) / 2u;
        decoder->byte_peak_depth = pulse->peak_depth;
        decoder->zero_bits = 1u;
        decoder->byte_saturated = pulse->saturated;
        decoder->receiving_byte = true;
        return true;
    }
    const int32_t iv = (int32_t)(effective_allowance_q8(decoder) * (BACKGROUND_SCALE / 256));
    if (!pulse->saturated && pulse->peak_depth <= 3 * iv &&
        pulse->peak_depth < decoder->byte_peak_depth / 8) {
        /* Inside one 87 us byte, an unsaturated blip <=3x noise allowance and
         * <12.5% of the byte's own optical flashes (where even a worst-case
         * 50/50 split flash keeps >=33%) is a post-TX supply PFM spike, not data. */
        return true;
    }
    uint32_t middle = pulse->earliest + (pulse->latest - pulse->earliest) / 2u;
    uint32_t elapsed = middle - decoder->start_reference;
    unsigned bit = (elapsed + INFRARED_BIT_CYCLES / 2) / INFRARED_BIT_CYCLES;
    bool compatible = bit < 9;
    uint32_t earliest = 0, latest = 0;
    if (compatible) {
        // One flash can produce separated illuminated observations. Repeated
        // observations in the same bit are compatible only if their onset bounds
        // still intersect the byte's start interval below; the bit stays zero.
        earliest = pulse_earliest - bit * MAXIMUM_BIT_CYCLES;
        latest = pulse_latest - bit * MINIMUM_BIT_CYCLES;
        if (later(earliest, decoder->start_latest) || later(decoder->start_earliest, latest)) {
            compatible = false;
        }
    }
    if (!compatible) {
        if (decoder->zero_bits == 1u && !decoder->byte_saturated &&
            decoder->byte_peak_depth <= 2 * iv &&
            (pulse->saturated || pulse->peak_depth >= 4 * decoder->byte_peak_depth)) {
            /* A barely-above-noise post-TX PFM glitch arrived right before a much
             * stronger real start bit and failed to align. Re-anchor on the real flash. */
            decoder->start_earliest = pulse_earliest;
            decoder->start_latest = pulse_latest;
            decoder->start_reference = middle;
            decoder->byte_peak_depth = pulse->peak_depth;
            decoder->byte_saturated = pulse->saturated;
            return true;
        }
        return false;
    }
    if (later(earliest, decoder->start_earliest)) {
        decoder->start_earliest = earliest;
    }
    if (later(decoder->start_latest, latest)) {
        decoder->start_latest = latest;
    }
    // Track the narrowed byte-grid phase across the 3-6 pulses in each byte.
    decoder->start_reference = decoder->start_earliest +
                               (decoder->start_latest - decoder->start_earliest) / 2u;
    if (pulse->peak_depth > decoder->byte_peak_depth) {
        decoder->byte_peak_depth = pulse->peak_depth;
    }
    decoder->byte_saturated |= pulse->saturated;
    decoder->zero_bits |= 1u << bit;
    return true;
}

static bool INFRARED_FAST_CODE __attribute__((noinline))
decode_observation(InfraredDecoder *decoder, const InfraredObservation *observation,
                   bool illuminated, int32_t depth, InfraredDecodedByte *byte)
{
    uint32_t release = observation->end_cycle - observation->duration;
    /* A recovering diode's current only decays; a new flash deepens the
     * measurement again by more than the measured noise. */
    int32_t rise = decoder->rearm_recovery == REARM_RECOVERY_LIMIT ? 0 : depth - decoder->previous_depth;
    decoder->previous_depth = depth;
    // Recovery light is neither a flash nor evidence that the line was dark.
    bool recovery = false;
    if (decoder->recovering && !illuminated) {
        decoder->recovering = false;
        decoder->recovering_count = 0;
    }
    if (decoder->rearm_recovery) {
        if (illuminated && !decoder->receiving_byte && !decoder->pulse.active &&
            rise <= (int32_t)(BACKGROUND_SCALE / 2)) {
            decoder->rearm_recovery--;
            illuminated = false;
            recovery = true;
        } else {
            decoder->rearm_recovery = 0;
        }
    }
    /* A flash that strongly discharges the pin leaves a decaying carrier tail,
     * and an overdriven wide pulse (>3.5 us) can trail past INFRARED_MAX_PULSE_CYCLES.
     * Decaying light whose onset no longer overlaps the active flash and arrives
     * strictly before the earliest possible next UART bit is that flash's tail. */
    const int32_t recovery_rise = (int32_t)(effective_allowance_q8(decoder) * (BACKGROUND_SCALE / 256));
    bool tail_decay = decoder->pulse.saturated
        ? (rise <= recovery_rise)
        : (!decoder->pulse.separated && rise < 0 && depth < decoder->pulse.peak_depth / 2);
    if (illuminated && decoder->pulse.active && tail_decay &&
        later(release - INFRARED_RELEASE_LEAD_CYCLES - INFRARED_MAX_PULSE_CYCLES, decoder->pulse.latest) &&
        later(decoder->pulse.earliest + MINIMUM_BIT_CYCLES - INFRARED_PULSE_JITTER_CYCLES,
              observation->end_cycle - CAPTURE_TIMESTAMP_TRAIL_CYCLES + INFRARED_INPUT_JITTER_CYCLES)) {
        illuminated = false;
        recovery = true;
        if (decoder->pulse.saturated && !decoder->recovering) {
            decoder->recovering = true;
            decoder->recovering_count = 0;
        }
    }
    uint32_t crossing = observation->end_cycle - CAPTURE_TIMESTAMP_TRAIL_CYCLES;
    if (illuminated) {
        if (decoder->consecutive_lit < 255u) {
            decoder->consecutive_lit++;
        }
    } else if (!recovery) {
        decoder->framing_errors = 0;
        decoder->consecutive_lit = 0;
    }
    if (!illuminated && !recovery && observation->duration >= INFRARED_MIN_PULSE_CYCLES) {
        decoder->quiet_bound = crossing - INFRARED_MIN_PULSE_CYCLES -
                               INFRARED_INPUT_JITTER_CYCLES;
        uint32_t from_release = release - INFRARED_RELEASE_LEAD_CYCLES;
        if (later(from_release, decoder->quiet_bound)) {
            decoder->quiet_bound = from_release;
        }
        decoder->quiet_ready = true;
    }
    uint32_t earliest = release - INFRARED_RELEASE_LEAD_CYCLES - INFRARED_MAX_PULSE_CYCLES;
    if (decoder->quiet_ready && !later(decoder->quiet_bound, earliest)) {
        /* Once the width bound is newer, the quiet witness is redundant.
         * Retire it during short quiet runs as well, before CCOUNT wraps. */
        decoder->quiet_ready = false;
    }
    if (!illuminated && !decoder->receiving_byte && !decoder->pulse.active) {
        if (!recovery) {
            track_quiet_noise(decoder, observation);
        } else {
            reset_quiet_window(decoder);
        }
        return false;
    }
    reset_quiet_window(decoder);
    uint32_t latest = crossing + INFRARED_INPUT_JITTER_CYCLES;
    if (illuminated && decoder->quiet_ready) {
        /* The final minimum-width portion of a background observation
         * cannot conceal the start of a supported flash that illuminates
         * the next measurement. Preserve that bound at byte boundaries. */
        if (later(decoder->quiet_bound, earliest)) {
            earliest = decoder->quiet_bound;
        }
        decoder->quiet_ready = false;
    }

    /* Retire the preceding byte before finishing a pulse belonging to the
     * next character. A long observation can straddle this boundary. */
    bool completed = false;
    uint32_t stop_end = decoder->start_latest + 9u * MAXIMUM_BIT_CYCLES +
                        INFRARED_PULSE_JITTER_CYCLES + INFRARED_MAX_PULSE_CYCLES +
                        INFRARED_RELEASE_LEAD_CYCLES;
    if (decoder->receiving_byte && !later(stop_end, release) &&
        (!decoder->pulse.active || later(decoder->pulse.earliest,
            decoder->start_latest + 9u * MAXIMUM_BIT_CYCLES +
            INFRARED_PULSE_JITTER_CYCLES))) {
        byte->completed_cycle = stop_end;
        byte->value = (uint8_t)(~(decoder->zero_bits >> 1) ^ 0xaau);
        byte->errors = 0;
        decoder->receiving_byte = false;
        decoder->byte_saturated = false;
        decoder->framing_errors = 0;
        completed = true;
    }

    if (decoder->pulse.active &&
        (later(earliest, decoder->pulse.latest) || (illuminated && decoder->pulse.separated))) {
        if (decoder->receiving_byte && !completed) {
            /* A long quiet-pad observation (~3.3 us) or -1.6% fast baud can bring
             * the next byte's start pulse before the conservative stop_end bound.
             * If the closing pulse lies cleanly past the stop bit (bit >= 10),
             * retire the finished byte first so this pulse starts the next byte. */
            uint32_t p_mid = decoder->pulse.earliest +
                             (decoder->pulse.latest - decoder->pulse.earliest) / 2u;
            uint32_t p_elapsed = p_mid - decoder->start_reference;
            if (p_elapsed >= 9u * INFRARED_BIT_CYCLES + INFRARED_BIT_CYCLES / 2u &&
                later(decoder->pulse.latest + INFRARED_PULSE_JITTER_CYCLES,
                      decoder->start_earliest + 9u * MINIMUM_BIT_CYCLES + INFRARED_BIT_CYCLES / 2u)) {
                byte->completed_cycle = decoder->pulse.earliest;
                byte->value = (uint8_t)(~(decoder->zero_bits >> 1) ^ 0xaau);
                byte->errors = 0;
                decoder->receiving_byte = false;
                decoder->byte_saturated = false;
                decoder->framing_errors = 0;
                completed = true;
            }
        }
        if (!finish_pulse(decoder)) {
            return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
        }
        decoder->pulse.active = false;
        // Recovery is light that continues straight on from a strong flash.
        if (decoder->pulse.saturated && (illuminated || decoder->recovering)) {
            if (!decoder->recovering) {
                decoder->recovering = true;
                decoder->recovering_count = 0;
            }
        } else {
            decoder->recovering = false;
            decoder->recovering_count = 0;
        }
    }
    if (illuminated && !decoder->pulse.active && decoder->recovering) {
        // Light that fades straight on from a strong flash starts nothing
        // until a new flash rises above the recovery trough past the measured
        // noise allowance. Bound recovery duration so a sudden jump to bright
        // daylight cannot pin the decoder in recovery forever; emit a framing
        // error via reject() so a stuck saturated tail is never silently corrupted.
        if (rise <= recovery_rise) {
            if (++decoder->recovering_count >= 48u) {
                return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
            }
            if (depth > decoder->previous_depth - rise) {
                decoder->previous_depth = depth - rise;
            }
            return completed;
        }
        decoder->recovering = false;
        decoder->recovering_count = 0;
    }
    if (illuminated) {
        if (!decoder->pulse.active) {
            decoder->pulse.earliest = earliest;
            decoder->pulse.latest = latest;
            decoder->pulse.peak_depth = depth;
            decoder->pulse.saturated = false;
            decoder->pulse.active = true;
            decoder->pulse.separated = false;
        } else {
            if (depth > decoder->pulse.peak_depth) {
                decoder->pulse.peak_depth = depth;
            }
            /* A measurement that begins after a saturated crossing, or a strictly
             * decaying carrier tail (<50% of peak), may hold only recovery light
             * after the flash ended and must not advance the flash onset bound. */
            bool recovered = (decoder->pulse.saturated &&
                              later(release, decoder->pulse.saturated_crossing)) ||
                             (rise < 0 && depth <= decoder->pulse.peak_depth / 2);
            if (!recovered && later(earliest, decoder->pulse.earliest)) {
                decoder->pulse.earliest = earliest;
            }
            if (later(decoder->pulse.latest, latest)) {
                decoder->pulse.latest = latest;
            }
        }
        /* Mark a pulse strong/saturated when it cuts at least a quarter of the
         * quiet background duration — works uniformly in dark pulled mode and
         * bright daylight floating mode, without misclassifying tiny PFM blips
         * near the pull-down boundary as saturating flashes. */
        bool strong_flash = decoder->background_lower > 0 &&
                            depth >= decoder->background_lower / 4;
        if (strong_flash && !decoder->pulse.saturated) {
            decoder->pulse.saturated = true;
            decoder->pulse.saturated_crossing = crossing;
        }
    } else if (decoder->pulse.active && !recovery &&
               observation->duration >= INFRARED_MIN_PULSE_CYCLES) {
        /* A full background measurement separates two flashes even when
         * their conservative onset intervals overlap. Short noisy samples
         * cannot split a slow edge this way. */
        decoder->pulse.separated = true;
    }
    return completed;
}

static void INFRARED_FAST_CODE __attribute__((noinline))
acquire_background(InfraredDecoder *decoder, const InfraredObservation *observation)
{
    uint32_t release = observation->end_cycle - observation->duration;
    int32_t upper = signal_upper_scaled(decoder, observation);
    int32_t lower = ((int32_t)observation->signal_duration - CAPTURE_TIMESTAMP_TRAIL_CYCLES - observation->sample_gap_cycles) * BACKGROUND_SCALE;
    uint32_t elapsed = release - decoder->background_cycle;
    if (!decoder->sample_count || elapsed > INFRARED_MAX_OBSERVATION_CYCLES * BACKGROUND_SCALE) {
        decoder->background_lower = lower;
        decoder->background_upper = upper;
        decoder->background_cycle = release;
        decoder->background_floating = (observation->floating_cycles == 0);
        decoder->sample_count = 1u;
        decoder->acquire_dips = 0;
        decoder->background_q8 = upper > 0 ? (uint32_t)upper / (BACKGROUND_SCALE / 256) : 0;
        return;
    }
    int32_t allow = (int32_t)(effective_allowance_q8(decoder) * (BACKGROUND_SCALE / 256));
    int32_t propagated_lower = decoder->background_lower - (int32_t)elapsed;
    int32_t propagated_upper = decoder->background_upper + (int32_t)elapsed;
    decoder->background_cycle = release;
    if (lower > propagated_lower + allow) {
        /* Previous samples sat inside a flash or dip; restart from the higher dark floor. */
        decoder->background_lower = lower;
        decoder->background_upper = upper;
        decoder->background_floating = (observation->floating_cycles == 0);
        decoder->sample_count = 1u;
        decoder->acquire_dips = 0;
    } else if (propagated_lower - upper > allow) {
        /* Brief downward dips (peer flashes or PFM spikes) hold the dark envelope instead
         * of livelocking acquisition; sustained drops (>=32 samples, ~30 us) snap to
         * brighter ambient without ever snapping onto an individual saturated flash. */
        if (++decoder->acquire_dips >= 32u) {
            decoder->background_lower = lower;
            decoder->background_upper = upper;
            decoder->background_floating = (observation->floating_cycles == 0);
            decoder->sample_count = 1u;
            decoder->acquire_dips = 0;
        } else {
            decoder->background_lower = propagated_lower;
            decoder->background_upper = propagated_upper;
        }
    } else {
        decoder->acquire_dips = 0;
        if (lower > propagated_lower) {
            decoder->background_lower = lower;
            decoder->background_floating = (observation->floating_cycles == 0);
        } else {
            decoder->background_lower = propagated_lower;
        }
        decoder->background_upper = upper < propagated_upper ? upper : propagated_upper;
        decoder->background_ready = ++decoder->sample_count >= 16u;
    }
    decoder->background_q8 = decoder->background_lower > 0
        ? (uint32_t)decoder->background_lower / (BACKGROUND_SCALE / 256) : 0;
}

/* Durations use 1/BACKGROUND_SCALE-cycle units. Background may change by one
 * duration cycle per BACKGROUND_SCALE elapsed CPU cycles; propagation subtracts
 * elapsed cycles directly. A pulse shortens a measurement below that bound.
 *
 * Each block spans one serial bit. Incoming observations form current; the
 * next block supplies future context for prior; resolved prior becomes ready.
 * past_key = lower + release and future_key = lower - release summarize the
 * two propagation directions. Forward/backward passes visit only prior, and
 * a quiet run can retire together because it cannot contain a pulse. */
static void INFRARED_FAST_CODE __attribute__((noinline))
resolve_prior_block(InfraredDecoder *decoder, uint32_t future_key, int32_t newest_lower)
{
    int32_t maximum = decoder->prior_lower_maximum;
    if (decoder->block_lower_maximum > maximum) {
        maximum = decoder->block_lower_maximum;
    }
    if (newest_lower > maximum) {
        maximum = newest_lower;
    }
    const int32_t input_variation = (int32_t)(effective_allowance_q8(decoder) * (BACKGROUND_SCALE / 256));
    bool all_quiet = decoder->prior_count && !decoder->ready_count &&
        maximum <= (int32_t)decoder->prior_upper_minimum &&
        decoder->background_lower <= ((int32_t)decoder->prior_upper_minimum - CAPTURE_TIMESTAMP_TRAIL_CYCLES) * BACKGROUND_SCALE;
    if (all_quiet) {
        unsigned last = (decoder->delayed_head + decoder->prior_count - 1u) %
                        INFRARED_LOOKAHEAD_OBSERVATIONS;
        InfraredDelayedObservation *prior = &decoder->delayed[last];
        uint32_t release = prior->observation.end_cycle - prior->observation.duration;
        uint32_t elapsed = release - decoder->background_cycle;
        int32_t lower = (int32_t)(decoder->prior_past_key - release);
        if (elapsed <= INFRARED_MAX_OBSERVATION_CYCLES * BACKGROUND_SCALE) {
            int32_t preceding = decoder->background_lower - (int32_t)elapsed;
            if (preceding > lower) {
                lower = preceding;
            }
        }
        int32_t ceiling = decoder->background_lower + (int32_t)elapsed;
        if (decoder->prior_lower_minimum > ceiling) {
            ceiling = decoder->prior_lower_minimum;
        }
        decoder->background_lower = lower < ceiling ? lower : ceiling;
        decoder->background_cycle = release;
        decoder->background_floating = (prior->observation.floating_cycles == 0);
        prior->depth = 0;
        prior->quiet_count = 1;
        goto prepared;
    }
    // Apply the same drift bound in both directions. One long measurement
    // must not raise the reference instantly and turn ordinary quiet samples
    // into light; if EVERY observation in the prior block sits above the drift
    // ceiling (e.g. a sudden shadow), allow the reference to follow prior_lower_minimum.
    int32_t initial_lower = decoder->background_lower;
    uint32_t initial_cycle = decoder->background_cycle;
    int32_t preceding_lower = initial_lower;
    uint32_t preceding_release = decoder->background_cycle;
    bool next_bg_floating = decoder->background_floating;
    for (unsigned offset = 0; offset < decoder->prior_count; offset++) {
        unsigned index = (decoder->delayed_head + decoder->ready_count + offset) %
                         INFRARED_LOOKAHEAD_OBSERVATIONS;
        InfraredDelayedObservation *prior = &decoder->delayed[index];
        const InfraredObservation *raw = &prior->observation;
        uint32_t release = raw->end_cycle - raw->duration;
        uint32_t elapsed = release - preceding_release;
        int32_t raw_lower = ((int32_t)raw->signal_duration - CAPTURE_TIMESTAMP_TRAIL_CYCLES - raw->sample_gap_cycles) * BACKGROUND_SCALE;
        preceding_lower = elapsed > INFRARED_MAX_OBSERVATION_CYCLES * BACKGROUND_SCALE
            ? raw_lower : preceding_lower - (int32_t)elapsed;
        int32_t ceiling = initial_lower + (int32_t)(release - initial_cycle);
        if (decoder->prior_lower_minimum > ceiling) {
            ceiling = decoder->prior_lower_minimum;
        }
        if (raw_lower > preceding_lower) {
            preceding_lower = raw_lower < ceiling ? raw_lower : ceiling;
            next_bg_floating = (raw->floating_cycles == 0);
        } else if (raw->floating_cycles && decoder->background_floating &&
                   raw->duration > raw->floating_cycles + 12u) {
            /* Quiet pulled samples well past the floating phase replace a stale floating mode. */
            next_bg_floating = false;
        }
        prior->preceding_lower = preceding_lower;
        preceding_release = release;
    }
    decoder->background_lower = preceding_lower;
    decoder->background_cycle = preceding_release;
    decoder->background_floating = next_bg_floating;

    uint32_t best_key = later(future_key, decoder->block_future_key)
        ? future_key : decoder->block_future_key;
    int32_t following_lower = 0;
    uint32_t following_release = 0;
    all_quiet = decoder->prior_count && !decoder->ready_count;
    unsigned quiet_count = 0;
    for (unsigned remaining = decoder->prior_count; remaining; remaining--) {
        unsigned index = (decoder->delayed_head + decoder->ready_count + remaining - 1u) %
                         INFRARED_LOOKAHEAD_OBSERVATIONS;
        InfraredDelayedObservation *prior = &decoder->delayed[index];
        const InfraredObservation *raw = &prior->observation;
        uint32_t release = raw->end_cycle - raw->duration;
        int32_t propagated = remaining == decoder->prior_count
            ? (int32_t)(best_key + release)
            : following_lower - (int32_t)(following_release - release);
        int32_t measured_upper = signal_upper_scaled(decoder, raw);
        int32_t raw_lower = ((int32_t)raw->signal_duration - CAPTURE_TIMESTAMP_TRAIL_CYCLES - raw->sample_gap_cycles) * BACKGROUND_SCALE;
        following_lower = raw_lower > propagated ? raw_lower : propagated;
        following_release = release;
        if (following_lower > prior->preceding_lower) {
            prior->preceding_lower = following_lower;
        }
        int32_t ceiling = initial_lower + (int32_t)(release - initial_cycle);
        if (decoder->prior_lower_minimum > ceiling) {
            ceiling = decoder->prior_lower_minimum;
        }
        if (prior->preceding_lower > ceiling) prior->preceding_lower = ceiling;
        prior->depth = prior->preceding_lower - measured_upper;
        if (prior->depth > input_variation) {
            quiet_count = 0;
            all_quiet = false;
            prior->quiet_count = 0;
        } else if (prior->depth > 0) {
            quiet_count = 0;
            all_quiet = false;
            prior->quiet_count = QUIET_WEAK_CANDIDATE;
        } else {
            if (quiet_count < QUIET_WEAK_CANDIDATE - 1u) quiet_count++;
            prior->quiet_count = quiet_count;
        }
    }
prepared:
    decoder->background_q8 = decoder->background_lower > 0
        ? (uint32_t)decoder->background_lower / (BACKGROUND_SCALE / 256) : 0;
    decoder->ready_count += decoder->prior_count;
    decoder->prior_count = decoder->current_count;
    decoder->prior_upper_minimum = decoder->block_upper_minimum;
    decoder->prior_lower_maximum = decoder->block_lower_maximum;
    decoder->prior_lower_minimum = decoder->block_lower_minimum;
    decoder->prior_past_key = decoder->block_past_key;
    decoder->current_count = 0;
    if (all_quiet) {
        if (!decoder->receiving_byte && !decoder->pulse.active &&
            !decoder->recovering && !decoder->rearm_recovery) {
            for (unsigned i = 0; i + 1u < decoder->ready_count; i++) {
                unsigned idx = (decoder->delayed_head + i) % INFRARED_LOOKAHEAD_OBSERVATIONS;
                track_quiet_noise(decoder, &decoder->delayed[idx].observation);
            }
        }
        decoder->delayed_head = (decoder->delayed_head + decoder->ready_count - 1u) %
                               INFRARED_LOOKAHEAD_OBSERVATIONS;
        decoder->ready_count = 1;
    }
}

static inline __attribute__((always_inline)) bool observe(InfraredDecoder *decoder,
                                                  const InfraredObservation *observation,
                                                  InfraredDecodedByte *byte)
{
    if (__builtin_expect(observation->flags != 0, 0)) {
        if (observation->flags & INFRARED_OBSERVATION_RECONFIGURE) {
            reset_decoder(decoder);
            decoder->floating_minimum = 0;
            decoder->floating_nominal = 0;
            decoder->floating_compensation_q8 = 256u;
            decoder->compensation_stale = true;
        } else if (observation->flags & INFRARED_OBSERVATION_REARM) {
            infrared_decoder_rearm(decoder);
        }
    }
    uint32_t release = observation->end_cycle - observation->duration;
    uint32_t unseen = release - decoder->previous_end;
    if (__builtin_expect((observation->flags & INFRARED_ERROR_ACQUISITION_GAP) ||
        observation->duration < CAPTURE_TIMESTAMP_TRAIL_CYCLES ||
        observation->duration > INFRARED_MAX_OBSERVATION_CYCLES || !observation->sample_gap_cycles ||
        (decoder->previous_end && unseen >= INFRARED_MIN_PULSE_CYCLES), 0)) {
        return reject(decoder, observation->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
    }
    decoder->previous_end = observation->end_cycle;
    if (observation->floating_cycles) {
        if (!decoder->floating_minimum || observation->floating_cycles < decoder->floating_minimum) {
            decoder->floating_minimum = observation->floating_cycles;
        }
        uint32_t nominal = observation->signal_duration + observation->floating_cycles;
        if (nominal >= observation->duration) {
            decoder->floating_nominal = (uint16_t)(nominal - observation->duration);
        }
    }
    if (__builtin_expect(!decoder->background_ready, 0)) {
        acquire_background(decoder, observation);
        return false;
    }
    int32_t raw_lower = ((int32_t)observation->signal_duration - CAPTURE_TIMESTAMP_TRAIL_CYCLES - observation->sample_gap_cycles) *
                        BACKGROUND_SCALE;
    uint32_t future_key = (uint32_t)raw_lower - release;
    if (decoder->current_count && release - decoder->block_start >= LOOKAHEAD_CYCLES) {
        resolve_prior_block(decoder, future_key, (int32_t)observation->signal_duration - observation->sample_gap_cycles);
    }
    unsigned queued = decoder->ready_count + decoder->prior_count + decoder->current_count;
    if (queued == INFRARED_LOOKAHEAD_OBSERVATIONS) {
        return reject(decoder, observation->end_cycle, INFRARED_ERROR_OVERRUN, byte);
    }
    unsigned tail = (decoder->delayed_head + queued) % INFRARED_LOOKAHEAD_OBSERVATIONS;
    decoder->delayed[tail].observation = *observation;
    uint32_t past_key = (uint32_t)raw_lower + release;
    if (!decoder->current_count) {
        decoder->block_upper_minimum = observation->signal_duration;
        decoder->block_lower_maximum = (int16_t)observation->signal_duration - observation->sample_gap_cycles;
        decoder->block_lower_minimum = raw_lower;
        decoder->block_gap = observation->sample_gap_cycles;
        decoder->block_uniform = true;
        decoder->block_past_key = past_key;
        decoder->block_start = release;
        decoder->block_future_key = future_key;
    } else if (decoder->block_uniform && observation->signal_duration == decoder->block_upper_minimum &&
               observation->sample_gap_cycles == decoder->block_gap) {
        decoder->block_past_key = past_key;
    } else {
        decoder->block_uniform = false;
        if (observation->signal_duration < decoder->block_upper_minimum) {
            decoder->block_upper_minimum = observation->signal_duration;
        }
        int16_t lower_duration = (int16_t)observation->signal_duration - observation->sample_gap_cycles;
        if (lower_duration > decoder->block_lower_maximum) {
            decoder->block_lower_maximum = lower_duration;
        }
        if (raw_lower < decoder->block_lower_minimum) {
            decoder->block_lower_minimum = raw_lower;
        }
        if (later(past_key, decoder->block_past_key)) {
            decoder->block_past_key = past_key;
        }
        if (later(future_key, decoder->block_future_key)) {
            decoder->block_future_key = future_key;
        }
    }
    decoder->current_count++;

    const int32_t input_variation = (int32_t)(effective_allowance_q8(decoder) * (BACKGROUND_SCALE / 256));
    const int32_t pair_threshold = input_variation + (input_variation >> 2) + (input_variation >> 3);
    while (decoder->ready_count) {
        unsigned head = decoder->delayed_head;
        unsigned quiet_count = decoder->delayed[head].quiet_count;
        if (quiet_count == QUIET_WEAK_CANDIDATE) {
            if (decoder->ready_count < 3u) {
                break;
            }
            unsigned next1 = (head + 1u) % INFRARED_LOOKAHEAD_OBSERVATIONS;
            unsigned next2 = (head + 2u) % INFRARED_LOOKAHEAD_OBSERVATIONS;
            int32_t dl = decoder->previous_depth;
            int32_t d0 = decoder->delayed[head].depth;
            int32_t d1 = decoder->delayed[next1].depth;
            int32_t d2 = decoder->delayed[next2].depth;
            int32_t flank = (dl > 0 ? dl : 0) + (d2 > 0 ? d2 : 0);
            int32_t notch_threshold = input_variation + (input_variation >> 2);
            bool split_pair = d1 > 0 && d1 <= input_variation &&
                              (d0 + d1 - flank > pair_threshold ||
                               (dl <= 0 && d2 <= 0 && d0 >= (input_variation >> 2) &&
                                d1 >= (input_variation >> 2) && d0 + d1 >= notch_threshold));
            if (split_pair) {
                /* A weak flash split across two adjacent measurements carries
                 * combined energy well above local quiet flanking samples. */
                decoder->delayed[head].quiet_count = 0;
                decoder->delayed[next1].quiet_count = 0;
                quiet_count = 0;
            } else {
                quiet_count = 1u;
            }
        }
        unsigned retired = quiet_count ? quiet_count : 1u;
        if (quiet_count > 1u && !decoder->receiving_byte && !decoder->pulse.active &&
            !decoder->recovering && !decoder->rearm_recovery) {
            for (unsigned i = 0; i + 1u < retired; i++) {
                unsigned idx = (head + i) % INFRARED_LOOKAHEAD_OBSERVATIONS;
                track_quiet_noise(decoder, &decoder->delayed[idx].observation);
            }
        }
        unsigned last = (head + retired - 1u) % INFRARED_LOOKAHEAD_OBSERVATIONS;
        InfraredObservation ready = decoder->delayed[last].observation;
        int32_t depth = decoder->delayed[last].depth;
        decoder->delayed_head = (head + retired) % INFRARED_LOOKAHEAD_OBSERVATIONS;
        decoder->ready_count -= retired;
        decoder->processed_cycle = ready.end_cycle;
        if (decode_observation(decoder, &ready, quiet_count == 0, depth, byte)) {
            return true;
        }
    }
    return false;
}

bool INFRARED_FAST_CODE infrared_decoder_consume(InfraredDecoder *decoder,
                                                 const InfraredObservation *observations,
                                                 unsigned count, unsigned *consumed,
                                                 InfraredDecodedByte *byte)
{
    unsigned index = 0;
    bool emitted = false;
    while (index < count) {
        emitted = observe(decoder, &observations[index++], byte);
        if (emitted) {
            break;
        }
    }
    *consumed = index;
    return emitted;
}

size_t infrared_encode_frame_width(const uint8_t *bytes, size_t length, uint32_t *symbols,
                                   size_t capacity, uint32_t pulse_ticks,
                                   uint32_t *last_pulse_tick, uint32_t *total_ticks) {
    if (!bytes || !length || length > INFRARED_MAX_FRAME || capacity < length * 10u) {
        return 0;
    }
    if (pulse_ticks < 100u) pulse_ticks = 100u;
    if (pulse_ticks > 160u) pulse_ticks = 160u;

    size_t symbol_count = 0;
    uint32_t elapsed_ticks = 0;
    uint32_t fractional_ticks = 0;
    uint32_t last_light = 0;

    for (size_t byte_index = 0; byte_index < length; byte_index++) {
        uint32_t serial_bits = ((uint32_t)(bytes[byte_index] ^ 0xAAu) << 1) | (1u << 9);
        for (unsigned bit_index = 0; bit_index < 10; bit_index++) {
            /* 80 MHz / 115,200 = 694 + 4/9 ticks. */
            uint32_t bit_ticks = 694;
            fractional_ticks += 4;
            if (fractional_ticks >= 9) {
                fractional_ticks -= 9;
                bit_ticks++;
            }

            if ((serial_bits & (1u << bit_index)) == 0) {
                symbols[symbol_count++] = pulse_ticks | (1u << 15) | ((bit_ticks - pulse_ticks) << 16);
                last_light = elapsed_ticks + pulse_ticks;
            } else {
                uint32_t first_half = bit_ticks / 2;
                symbols[symbol_count++] = first_half | ((bit_ticks - first_half) << 16);
            }
            elapsed_ticks += bit_ticks;
        }
    }

    if (last_pulse_tick) {
        *last_pulse_tick = last_light;
    }
    if (total_ticks) {
        *total_ticks = elapsed_ticks;
    }
    return symbol_count;
}

size_t infrared_encode_frame(const uint8_t *bytes, size_t length, uint32_t *symbols,
                             size_t capacity, uint32_t *last_pulse_tick, uint32_t *total_ticks) {
    /* 130 ticks = 1.625 us = exact 3/16 IrDA SIR bit width. */
    return infrared_encode_frame_width(bytes, length, symbols, capacity, 130u,
                                       last_pulse_tick, total_ticks);
}
