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
#define LIVE_NOISE_WINDOWS 64u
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
    decoder->floating_compensation_q8 = 256;
    decoder->compensation_stale = true;
    decoder->quiet_window_valid = true;
}

void infrared_decoder_measure_noise(InfraredDecoder *decoder,
                                    const InfraredObservation *observations, unsigned count)
{
    // A peer may already be transmitting. Measure short quiet windows and
    // trim the upper quarter: partial pulses can fit below the span limit too.
    // A weak discovery probe shortens only a few samples, by less than the
    // span limit, so a window drops samples that stand apart from the rest.
    unsigned spans[MAXIMUM_QUIET_VARIATION + 1] = {0};
    unsigned windows = 0;
    uint64_t bg_sum = 0;
    unsigned bg_windows = 0;
    int64_t variance_by_span[MAXIMUM_QUIET_VARIATION + 1] = {0};
    int64_t covariance_by_span[MAXIMUM_QUIET_VARIATION + 1] = {0};
    for (unsigned start = 0; start + 64 <= count; start += 64) {
        uint16_t lowest[PULSE_SAMPLES + 1];
        unsigned kept = 0;
        uint32_t highest_lower = 0;
        bool valid = true;
        for (unsigned i = start; i < start + 64; ++i) {
            const InfraredObservation *sample = &observations[i];
            if (sample->flags || !sample->sample_gap_cycles ||
                sample->signal_duration <= sample->sample_gap_cycles ||
                sample->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                valid = false;
                break;
            }
            uint32_t lower = sample->signal_duration - sample->sample_gap_cycles;
            unsigned j = kept < PULSE_SAMPLES + 1 ? kept++ : PULSE_SAMPLES + 1;
            for (; j && lowest[j - 1] > sample->signal_duration; --j) {
                if (j <= PULSE_SAMPLES) lowest[j] = lowest[j - 1];
            }
            if (j <= PULSE_SAMPLES) lowest[j] = sample->signal_duration;
            if (lower > highest_lower) highest_lower = lower;
        }
        // A peer flash shortens a few samples far below the rest. Smooth noise,
        // ripple and bus stalls keep the window's true minimum.
        uint32_t lowest_upper = !valid ? 0
            : lowest[PULSE_SAMPLES] - lowest[0] >= PULSE_GAP_CYCLES ? lowest[PULSE_SAMPLES] : lowest[0];
        unsigned span = highest_lower > lowest_upper ? highest_lower - lowest_upper : 0;
        bool untrimmed_quiet = valid && highest_lower <= lowest[0] + MAXIMUM_QUIET_VARIATION;
        if (valid && span <= MAXIMUM_QUIET_VARIATION) {
            spans[span]++;
            windows++;
            bg_sum += highest_lower;
            bg_windows++;
        }
        if (untrimmed_quiet) {
            int64_t n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
            unsigned least = UINT16_MAX;
            for (unsigned i = start; i < start + 64; ++i) {
                unsigned floating = observations[i].floating_cycles;
                if (floating && floating < least) least = floating;
            }
            for (unsigned i = start; i < start + 64; ++i) {
                const InfraredObservation *sample = &observations[i];
                if (!sample->floating_cycles) continue;
                // A delayed write can leave the pin already below threshold at the
                // first pulled read. Its signal is the measurement floor, not a slope.
                if (sample->floating_cycles > least &&
                    sample->sample_gap_cycles > sample->floating_cycles - least + 4u) continue;
                int64_t x = sample->floating_cycles, y = sample->signal_duration;
                n++; sx += x; sy += y; sxx += x * x; sxy += x * y;
            }
            variance_by_span[span] += n * sxx - sx * sx;
            covariance_by_span[span] += sx * sy - n * sxy;
        }
    }
    // Within-window covariance excludes slow lighting drift. Trim pulse-bearing
    // windows using the same quiet percentile before fitting mux-delay effects.
    int64_t variance = 0, covariance = 0;
    unsigned cumulative = 0;
    for (unsigned span = 0; windows && span <= MAXIMUM_QUIET_VARIATION; span++) {
        cumulative += spans[span];
        variance += variance_by_span[span];
        covariance += covariance_by_span[span];
        if (cumulative * 4 < windows * 3) continue;
        unsigned variation = span + NOMINAL_INPUT_VARIATION;
        if (variation > MAXIMUM_QUIET_VARIATION) variation = MAXIMUM_QUIET_VARIATION;
        decoder->jitter_allowance_q8 = variation * 256u;
        decoder->noise_bg_cycles = bg_windows ? (uint16_t)(bg_sum / bg_windows) : 0;
        if (variance > 0) {
            uint64_t correction = covariance > 0 ? (uint64_t)covariance * 256 / variance : 0;
            decoder->floating_compensation_q8 = correction < 256 ? correction : 256;
            decoder->compensation_stale = false;
        } else {
            decoder->compensation_stale = true;
        }
        break;
    }
}

// A delayed mux write integrates extra ambient current. Keep the raw lower
// bound and compensate the upper bound using the quiet-line slope.
static inline unsigned signal_upper(const InfraredDecoder *decoder,
                                    const InfraredObservation *observation)
{
    unsigned extra = observation->floating_cycles > decoder->floating_minimum
        ? observation->floating_cycles - decoder->floating_minimum : 0;
    if (extra && observation->sample_gap_cycles > extra + 6u &&
        decoder->background_ready &&
        decoder->background_lower <=
            (int32_t)(decoder->floating_minimum + INFRARED_INPUT_JITTER_CYCLES) * BACKGROUND_SCALE) {
        /* When bright ambient light already brings quiet crossings to the end
         * of the floating phase, a stalled mux write whose first pulled read is
         * already low only bounds the crossing at or before that read. */
        return observation->signal_duration + extra;
    }
    return observation->signal_duration + ((extra * decoder->floating_compensation_q8 + 255) >> 8);
}

/* In floating mode (bright ambient), timing jitter from fixed V_trip voltage
 * ripple scales inversely with ambient current (linearly with background
 * duration). Scale the excess noise allowance when bright ambient dims. */
static inline uint32_t effective_allowance_q8(const InfraredDecoder *decoder)
{
    uint32_t allow = decoder->jitter_allowance_q8;
    bool floating_ambient = !decoder->floating_minimum ||
        decoder->background_lower <=
            (int32_t)(decoder->floating_minimum + INFRARED_INPUT_JITTER_CYCLES) * BACKGROUND_SCALE;
    if (decoder->background_ready && decoder->noise_bg_cycles && floating_ambient) {
        uint32_t bg = (uint32_t)(decoder->background_lower / BACKGROUND_SCALE) +
                      CAPTURE_TIMESTAMP_TRAIL_CYCLES;
        if (bg > decoder->noise_bg_cycles && allow > NOMINAL_INPUT_VARIATION * 256u) {
            uint32_t excess = allow - NOMINAL_INPUT_VARIATION * 256u;
            uint32_t scaled = NOMINAL_INPUT_VARIATION * 256u +
                              (uint32_t)(((uint64_t)excess * bg + decoder->noise_bg_cycles - 1u) /
                                         decoder->noise_bg_cycles);
            if (scaled > MAXIMUM_QUIET_VARIATION * 256u) {
                scaled = MAXIMUM_QUIET_VARIATION * 256u;
            }
            return scaled;
        }
    }
    return allow;
}

static void INFRARED_FAST_CODE reset_decoder(InfraredDecoder *decoder)
{
    uint32_t variation = decoder->jitter_allowance_q8;
    uint32_t floating = decoder->floating_minimum;
    uint32_t correction = decoder->floating_compensation_q8;
    uint16_t noise_bg = decoder->noise_bg_cycles;
    bool stale = decoder->compensation_stale;
    infrared_decoder_init(decoder);
    decoder->jitter_allowance_q8 = variation;
    decoder->floating_minimum = floating;
    decoder->floating_compensation_q8 = correction;
    decoder->noise_bg_cycles = noise_bg;
    decoder->compensation_stale = stale;
}

void INFRARED_FAST_CODE infrared_decoder_rearm(InfraredDecoder *decoder)
{
    decoder->previous_end = 0;
    decoder->processed_cycle = 0;
    decoder->receiving_byte = false;
    /* Any residual decaying diode tail right after a TX turn fades monotonically
     * for up to ~24 samples (~60 us). Quantized flat plateaus on that decay still
     * see depth grow by at most elapsed cycles (< BACKGROUND_SCALE/2) from backward
     * background propagation, whereas a real flash shortens signal_upper by >= 2
     * cycles; a quiet sample, rising peer flash, or expiry clears recovery. */
    decoder->recovering = false;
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
    decoder->quiet_window_highest_lower = 0;
    decoder->quiet_window_valid = true;
    if (!decoder->background_ready) {
        decoder->sample_count = 0;
    }
}

static bool INFRARED_FAST_CODE __attribute__((noinline)) reject(InfraredDecoder *decoder, uint32_t cycle,
                                     uint8_t error, InfraredDecodedByte *byte)
{
    if (error == INFRARED_ERROR_FRAMING && decoder->consecutive_lit < 4u &&
        ++decoder->framing_errors < 2u) {
        /* Keep the calibrated background and lookahead queue intact on an
         * isolated framing error so there is no blind re-acquisition gap.
         * Continuously lit observations or back-to-back framing errors with no
         * intervening quiet sample indicate a stale background after a rapid
         * ambient jump and trigger a full reset. */
        decoder->receiving_byte = false;
        decoder->recovering = false;
        decoder->quiet_ready = false;
        decoder->pulse.active = false;
    } else {
        reset_decoder(decoder);
    }
    byte->completed_cycle = cycle;
    byte->value = 0;
    byte->errors = error;
    byte->weak_bit = 0;
    byte->weak_margin = UINT16_MAX;
    return true;
}

static void INFRARED_FAST_CODE reset_quiet_window(InfraredDecoder *decoder)
{
    decoder->quiet_window_samples = 0;
    decoder->quiet_window_highest_lower = 0;
    decoder->quiet_window_valid = true;
}

/* Update the noise allowance and floating-phase slope during confirmed quiet
 * stretches so transient startup contention never blinds weak links and large
 * lighting shifts ("press Connect, then aim") converge quickly live. */
static void INFRARED_FAST_CODE track_quiet_noise(InfraredDecoder *decoder,
                                                 const InfraredObservation *sample)
{
    if (sample->flags || !sample->sample_gap_cycles ||
        sample->signal_duration <= sample->sample_gap_cycles ||
        sample->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
        decoder->quiet_window_valid = false;
    } else if (decoder->quiet_window_valid) {
        uint16_t sig = sample->signal_duration;
        uint16_t lower = sig - sample->sample_gap_cycles;
        unsigned idx = decoder->quiet_window_samples;
        decoder->quiet_window_flt[idx] = sample->floating_cycles;
        decoder->quiet_window_sig[idx] = sig;
        decoder->quiet_window_gap[idx] = sample->sample_gap_cycles;
        unsigned kept = idx < PULSE_SAMPLES + 1u ? idx : PULSE_SAMPLES + 1u;
        unsigned j = kept;
        for (; j && decoder->quiet_window_lowest[j - 1] > sig; --j) {
            if (j <= PULSE_SAMPLES) {
                decoder->quiet_window_lowest[j] = decoder->quiet_window_lowest[j - 1];
            }
        }
        if (j <= PULSE_SAMPLES) {
            decoder->quiet_window_lowest[j] = sig;
        }
        if (lower > decoder->quiet_window_highest_lower) {
            decoder->quiet_window_highest_lower = lower;
        }
    }
    if (++decoder->quiet_window_samples < 64u) {
        return;
    }
    if (decoder->quiet_window_valid) {
        uint32_t lowest_upper = decoder->quiet_window_lowest[PULSE_SAMPLES] -
                                decoder->quiet_window_lowest[0] >= PULSE_GAP_CYCLES
            ? decoder->quiet_window_lowest[PULSE_SAMPLES]
            : decoder->quiet_window_lowest[0];
        unsigned span = decoder->quiet_window_highest_lower > lowest_upper
            ? decoder->quiet_window_highest_lower - lowest_upper : 0;
        bool untrimmed_quiet = decoder->quiet_window_highest_lower <=
                               decoder->quiet_window_lowest[0] + MAXIMUM_QUIET_VARIATION;
        if (untrimmed_quiet && span <= MAXIMUM_QUIET_VARIATION) {
            int64_t n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
            unsigned least = UINT16_MAX;
            for (unsigned i = 0; i < 64u; ++i) {
                unsigned flt = decoder->quiet_window_flt[i];
                if (flt && flt < least) least = flt;
            }
            for (unsigned i = 0; i < 64u; ++i) {
                unsigned flt = decoder->quiet_window_flt[i];
                if (!flt) continue;
                if (flt > least && decoder->quiet_window_gap[i] > flt - least + 4u) continue;
                int64_t x = flt, y = decoder->quiet_window_sig[i];
                n++; sx += x; sy += y; sxx += x * x; sxy += x * y;
            }
            int64_t var = n * sxx - sx * sx;
            int64_t cov = sx * sy - n * sxy;
            decoder->live_var_by_span[span] += var;
            decoder->live_cov_by_span[span] += cov;
            if (decoder->noise_bg_cycles) {
                unsigned cur_bg = decoder->quiet_window_highest_lower;
                unsigned diff = cur_bg > decoder->noise_bg_cycles
                    ? cur_bg - decoder->noise_bg_cycles
                    : decoder->noise_bg_cycles - cur_bg;
                if (diff > 20u) {
                    decoder->compensation_stale = true;
                }
            }
            if (decoder->compensation_stale && n >= 32) {
                decoder->live_pulled_var += var;
                decoder->live_pulled_cov += cov;
                if (decoder->live_pulled_windows < 255u) {
                    decoder->live_pulled_windows++;
                }
                if (decoder->live_pulled_windows >= 4u && decoder->live_pulled_var > 0) {
                    uint64_t corr = decoder->live_pulled_cov > 0
                        ? (uint64_t)decoder->live_pulled_cov * 256 / decoder->live_pulled_var : 0;
                    decoder->floating_compensation_q8 = corr < 256 ? corr : 256;
                    decoder->noise_bg_cycles = decoder->quiet_window_highest_lower;
                    decoder->compensation_stale = false;
                    decoder->live_pulled_windows = 0;
                    decoder->live_pulled_var = 0;
                    decoder->live_pulled_cov = 0;
                } else if (decoder->floating_minimum && decoder->background_ready) {
                    if (decoder->background_lower <=
                        (int32_t)(decoder->floating_minimum + 48u) * BACKGROUND_SCALE) {
                        /* Transitioned from dark startup toward the floating edge:
                         * conservatively protect against stall-induced phantom flashes. */
                        decoder->floating_compensation_q8 = 256u;
                    } else if (decoder->live_pulled_windows >= 2u &&
                               decoder->background_lower >
                                   (int32_t)(decoder->floating_minimum + 40u) * BACKGROUND_SCALE &&
                               decoder->floating_compensation_q8 == 256u) {
                        /* Transitioned from bright floating startup into dim pulled
                         * light before observing stalls: drop unmeasured 1.0 slope early. */
                        decoder->floating_compensation_q8 = 32u;
                    }
                }
            }
        }
        if (span <= MAXIMUM_QUIET_VARIATION) {
            decoder->live_spans[span]++;
            if (++decoder->live_windows >= LIVE_NOISE_WINDOWS) {
                unsigned cumulative = 0;
                int64_t variance = 0, covariance = 0;
                for (unsigned s = 0; s <= MAXIMUM_QUIET_VARIATION; s++) {
                    cumulative += decoder->live_spans[s];
                    variance += decoder->live_var_by_span[s];
                    covariance += decoder->live_cov_by_span[s];
                    if (cumulative * 4u < LIVE_NOISE_WINDOWS * 3u) continue;
                    unsigned next_var = s + NOMINAL_INPUT_VARIATION;
                    if (next_var > MAXIMUM_QUIET_VARIATION) next_var = MAXIMUM_QUIET_VARIATION;
                    decoder->jitter_allowance_q8 = next_var * 256u;
                    decoder->noise_bg_cycles = decoder->quiet_window_highest_lower;
                    if (variance > 0) {
                        uint64_t corr = covariance > 0
                            ? (uint64_t)covariance * 256 / variance : 0;
                        decoder->floating_compensation_q8 = corr < 256 ? corr : 256;
                        decoder->compensation_stale = false;
                    }
                    break;
                }
                memset(decoder->live_spans, 0, sizeof(decoder->live_spans));
                memset(decoder->live_var_by_span, 0, sizeof(decoder->live_var_by_span));
                memset(decoder->live_cov_by_span, 0, sizeof(decoder->live_cov_by_span));
                decoder->live_windows = 0;
                decoder->live_pulled_windows = 0;
                decoder->live_pulled_var = 0;
                decoder->live_pulled_cov = 0;
            }
        }
    }
    reset_quiet_window(decoder);
}

/* Each illuminated observation bounds when its pulse could have begun.
 * Intersecting those intervals groups consecutive observations of one pulse.
 * The first pulse is the start bit; later pulses must fit a data-bit position
 * for a start time still possible at +/-1% serial-clock error. Optical edge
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
        memset(decoder->bit_energy, 0, sizeof(decoder->bit_energy));
        memset(decoder->bit_peak, 0, sizeof(decoder->bit_peak));
        memset(decoder->bit_guard_sum, 0, sizeof(decoder->bit_guard_sum));
        memset(decoder->bit_guard_count, 0, sizeof(decoder->bit_guard_count));
        memset(decoder->bit_slot_count, 0, sizeof(decoder->bit_slot_count));
        decoder->receiving_byte = true;
        return true;
    }
    const int32_t iv = (int32_t)(effective_allowance_q8(decoder) * (BACKGROUND_SCALE / 256));
    if (decoder->byte_saturated && !pulse->saturated &&
        pulse->peak_depth <= 2 * iv &&
        pulse->peak_depth < decoder->byte_peak_depth / 16) {
        /* Inside a saturated byte (~87 us), a barely-above-noise unsaturated blip
         * (<=2x allowance and <6.25% of the byte's own flash depth) is a supply PFM
         * spike or residual recovery ripple rather than a data pulse. Ignore it. */
        return true;
    }
    uint32_t middle = pulse->earliest + (pulse->latest - pulse->earliest) / 2u;
    uint32_t elapsed = middle - decoder->start_reference;
    unsigned bit = (elapsed + INFRARED_BIT_CYCLES / 2) / INFRARED_BIT_CYCLES;
    if (bit >= 9) {
        return false;
    }
    // One flash can produce separated illuminated observations. Repeated
    // observations in the same bit are compatible only if their onset bounds
    // still intersect the byte's start interval below; the bit stays zero.
    uint32_t earliest = pulse_earliest - bit * MAXIMUM_BIT_CYCLES;
    uint32_t latest = pulse_latest - bit * MINIMUM_BIT_CYCLES;
    if (later(earliest, decoder->start_latest) || later(decoder->start_earliest, latest)) {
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

static bool INFRARED_FAST_CODE __attribute__((noinline)) decode_observation(InfraredDecoder *decoder,
                                                   const InfraredObservation *observation,
                                                   bool illuminated, int32_t depth,
                                                   InfraredDecodedByte *byte)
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
    /* A flash that discharges the pin within the floating phase was lit then.
     * Light whose possible onset no longer overlaps that flash's cannot be the
     * same flash, and light that must have begun before the next bit cannot be
     * the next flash: it is the diode recovering, however strong the flash. */
    if (illuminated && decoder->pulse.active && decoder->pulse.saturated &&
        later(release - INFRARED_RELEASE_LEAD_CYCLES - INFRARED_MAX_PULSE_CYCLES, decoder->pulse.latest) &&
        later(decoder->pulse.earliest + MINIMUM_BIT_CYCLES - INFRARED_PULSE_JITTER_CYCLES,
              observation->end_cycle - CAPTURE_TIMESTAMP_TRAIL_CYCLES + INFRARED_INPUT_JITTER_CYCLES)) {
        illuminated = false;
        recovery = true;
        decoder->recovering = true;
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
        const int32_t iv = (int32_t)(effective_allowance_q8(decoder) * (BACKGROUND_SCALE / 256));
        const int32_t matched_threshold = iv + (iv >> 3);
        uint8_t weak_bit = 0;
        uint16_t weak_margin = UINT16_MAX;
        for (unsigned bit = 1u; bit <= 8u; bit++) {
            int32_t left_guard = decoder->bit_guard_count[bit - 1u]
                ? decoder->bit_guard_sum[bit - 1u] / (int32_t)decoder->bit_guard_count[bit - 1u] : 0;
            int32_t right_guard = decoder->bit_guard_count[bit]
                ? decoder->bit_guard_sum[bit] / (int32_t)decoder->bit_guard_count[bit] : 0;
            int32_t flank_guard = left_guard + right_guard;
            int32_t baseline = (flank_guard >> 1) * (int32_t)decoder->bit_slot_count[bit];
            int32_t net = decoder->bit_energy[bit] - baseline - flank_guard;
            int32_t margin = -1;
            if ((decoder->zero_bits & (1u << bit)) == 0) {
                if (!decoder->byte_saturated && flank_guard <= iv && net > matched_threshold) {
                    /* Synchronous matched-filter promotion on unsaturated weak links:
                     * integrated charge concentrated on bit k's grid above flanking mean. */
                    decoder->zero_bits |= 1u << bit;
                    margin = net - matched_threshold;
                } else if (!decoder->byte_saturated && flank_guard <= iv && net > (iv >> 2)) {
                    /* Borderline analog energy below threshold (soft erasure). */
                    margin = matched_threshold - net;
                }
            } else if (!decoder->byte_saturated && decoder->bit_peak[bit] < iv + (iv >> 1)) {
                /* Barely-crossing pulse (borderline zero bit). */
                margin = net > matched_threshold ? net - matched_threshold : 0;
            }
            if (margin >= 0) {
                uint32_t scaled = (uint32_t)margin / (BACKGROUND_SCALE / 16);
                if (scaled < weak_margin) {
                    weak_margin = (uint16_t)scaled;
                    weak_bit = (uint8_t)(bit - 1u);
                }
            }
        }
        byte->completed_cycle = stop_end;
        byte->value = (uint8_t)(~(decoder->zero_bits >> 1) ^ 0xaau);
        byte->errors = 0;
        byte->weak_bit = weak_bit;
        byte->weak_margin = weak_margin;
        decoder->receiving_byte = false;
        decoder->byte_saturated = false;
        decoder->framing_errors = 0;
        completed = true;
    }

    if (decoder->receiving_byte && !decoder->byte_saturated && !recovery && !decoder->recovering) {
        int32_t rel_mid = (int32_t)((release + (crossing - release) / 2u) - decoder->start_reference);
        if (rel_mid > 700 && rel_mid < 1803) {
            if (decoder->bit_guard_count[0] < 255u) decoder->bit_guard_count[0]++;
            if (depth > 0) decoder->bit_guard_sum[0] += depth;
        }
        for (unsigned bit = 1u; bit <= 8u; bit++) {
            int32_t slot = (int32_t)(bit * INFRARED_BIT_CYCLES);
            if (rel_mid >= slot - 280 && rel_mid <= slot + 700) {
                if (decoder->bit_slot_count[bit] < 255u) decoder->bit_slot_count[bit]++;
                if (depth > 0) {
                    decoder->bit_energy[bit] += depth;
                    if (depth > decoder->bit_peak[bit]) {
                        decoder->bit_peak[bit] = depth;
                    }
                }
            } else if (rel_mid > slot + 700 && rel_mid < slot + 1803) {
                if (decoder->bit_guard_count[bit] < 255u) decoder->bit_guard_count[bit]++;
                if (depth > 0) decoder->bit_guard_sum[bit] += depth;
            }
        }
    }

    if (decoder->pulse.active &&
        (later(earliest, decoder->pulse.latest) || (illuminated && decoder->pulse.separated))) {
        if (!finish_pulse(decoder)) {
            return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
        }
        decoder->pulse.active = false;
        // Recovery is light that continues straight on from a saturating flash.
        decoder->recovering = decoder->pulse.saturated && (illuminated || decoder->recovering);
    }
    if (illuminated && !decoder->pulse.active && decoder->recovering) {
        // Light that fades straight on from a saturating flash starts nothing
        // until a new flash rises above the recovery trough past synchronizer jitter.
        if (rise <= (int32_t)(INFRARED_INPUT_JITTER_CYCLES * BACKGROUND_SCALE)) {
            if (depth > decoder->previous_depth - rise) {
                decoder->previous_depth = depth - rise;
            }
            return completed;
        }
        decoder->recovering = false;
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
            /* A measurement that begins after a saturated one may hold only
             * the diode's recovery, which can itself keep the pin saturated,
             * so it cannot bound when the flash began. */
            bool recovered = decoder->pulse.saturated &&
                             later(release, decoder->pulse.saturated_crossing);
            if (!recovered && later(earliest, decoder->pulse.earliest)) {
                decoder->pulse.earliest = earliest;
            }
            if (later(decoder->pulse.latest, latest)) {
                decoder->pulse.latest = latest;
            }
        }
        /* Bright room light alone can end the floating phase. A saturated
         * measurement marks a flash while the background outlasts the floating
         * phase, or when the flash itself cuts the discharge time at least in
         * half even under bright ambient light. */
        bool line_saturated = !decoder->floating_minimum ||
                              decoder->background_lower / BACKGROUND_SCALE + CAPTURE_TIMESTAMP_TRAIL_CYCLES <=
                              (int32_t)decoder->floating_minimum;
        bool strong_flash = (!observation->floating_cycles && !line_saturated) ||
                            (decoder->background_lower > 0 && depth >= decoder->background_lower / 2);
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

static void INFRARED_FAST_CODE __attribute__((noinline)) acquire_background(InfraredDecoder *decoder,
                                                  const InfraredObservation *observation)
{
    uint32_t release = observation->end_cycle - observation->duration;
    int32_t upper = (int32_t)(signal_upper(decoder, observation) - CAPTURE_TIMESTAMP_TRAIL_CYCLES) * BACKGROUND_SCALE;
    int32_t lower = ((int32_t)observation->signal_duration - CAPTURE_TIMESTAMP_TRAIL_CYCLES - observation->sample_gap_cycles) * BACKGROUND_SCALE;
    uint32_t elapsed = release - decoder->background_cycle;
    if (!decoder->sample_count || elapsed > INFRARED_MAX_OBSERVATION_CYCLES * BACKGROUND_SCALE) {
        decoder->background_lower = lower;
        decoder->background_upper = upper;
    } else {
        decoder->background_lower -= elapsed;
        if (lower > decoder->background_lower) {
            decoder->background_lower = lower;
        }
        decoder->background_upper += elapsed;
        if (upper < decoder->background_upper) {
            decoder->background_upper = upper;
        }
    }
    decoder->background_cycle = release;
    if (decoder->background_lower - decoder->background_upper >
        (int32_t)(decoder->jitter_allowance_q8 * (BACKGROUND_SCALE / 256))) {
        decoder->sample_count = 0;
        return;
    }
    decoder->background_ready = ++decoder->sample_count >= 32u;
    decoder->background_q8 = upper / (BACKGROUND_SCALE / 256);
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
        decoder->background_lower = lower < ceiling ? lower : ceiling;
        decoder->background_cycle = release;
        prior->depth = 0;
        prior->quiet_count = 1;
        goto prepared;
    }
    // Apply the same drift bound in both directions. One long measurement
    // must not raise the reference instantly and turn ordinary quiet samples
    // into light; the later block can confirm a falling background instead.
    int32_t initial_lower = decoder->background_lower;
    uint32_t initial_cycle = decoder->background_cycle;
    int32_t preceding_lower = initial_lower;
    uint32_t preceding_release = decoder->background_cycle;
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
        if (raw_lower > preceding_lower) {
            preceding_lower = raw_lower < ceiling ? raw_lower : ceiling;
        }
        prior->preceding_lower = preceding_lower;
        preceding_release = release;
    }
    decoder->background_lower = preceding_lower;
    decoder->background_cycle = preceding_release;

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
        int32_t measured_upper = ((int32_t)signal_upper(decoder, raw) - CAPTURE_TIMESTAMP_TRAIL_CYCLES) * BACKGROUND_SCALE;
        int32_t raw_lower = ((int32_t)raw->signal_duration - CAPTURE_TIMESTAMP_TRAIL_CYCLES - raw->sample_gap_cycles) * BACKGROUND_SCALE;
        following_lower = raw_lower > propagated ? raw_lower : propagated;
        following_release = release;
        if (following_lower > prior->preceding_lower) {
            prior->preceding_lower = following_lower;
        }
        int32_t ceiling = initial_lower + (int32_t)(release - initial_cycle);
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
    decoder->prior_past_key = decoder->block_past_key;
    decoder->current_count = 0;
    if (all_quiet) {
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
    if (observation->floating_cycles && (!decoder->floating_minimum ||
        observation->floating_cycles < decoder->floating_minimum)) {
        decoder->floating_minimum = observation->floating_cycles;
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
            if (d1 > 0 && d1 <= input_variation && d0 + d1 - flank > pair_threshold) {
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
