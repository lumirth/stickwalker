#include "ir_framer.h"
#include "ir_physics.h"
#include "infrared.h"
#include <string.h>

enum {
    MIN_PULSE_TICKS = 64u,
    MAX_PULSE_TICKS = 160u,
    MAX_BIT_PULSE_END_CYCLES = 1080u,
    MAX_SAT_PULSE_END_CYCLES = 1020u
};

static inline unsigned popcount16(uint16_t mask)
{
    unsigned count = 0;
    while (mask) {
        mask &= (uint16_t)(mask - 1u);
        ++count;
    }
    return count;
}

void INFRARED_FAST_CODE ir_framer_reset(InfraredDecoder *decoder)
{
    decoder->receiving_byte = false;
    decoder->framer.hyp_count = 0;
    decoder->framer.byte_saturated = false;
    decoder->framer.quiet_ready = false;
    decoder->framer.start_stalled = false;
    decoder->framer.consecutive_lit = 0;
    decoder->framer.zero_bits = 0;
}

void INFRARED_FAST_CODE ir_framer_close_bits(InfraredDecoder *decoder)
{
    for (unsigned i = 0; i < decoder->framer.hyp_count; ++i) {
        decoder->framer.hyps[i].last_bit_closed = true;
    }
}

static inline uint32_t hyp_rate_width(const InfraredByteHypothesis *h, unsigned rate)
{
    uint32_t e = h->start_earliest + (rate == 0u ? h->e_lo_off : (rate == 1u ? h->e_mid_off : 0u));
    uint32_t l = h->start_latest - (rate == 2u ? h->l_hi_off : (rate == 1u ? h->l_mid_off : 0u));
    return ir_earlier(e, l) ? (l - e) : 0u;
}

static inline uint32_t best_rate_support(int8_t bias, uint32_t s0, uint32_t s1, uint32_t s2)
{
    /* Once >= 2 prior bytes in this packet establish a slow or fast peer clock,
     * exclude the opposite +/-1.6% baud branch so a shifted false hypothesis
     * cannot jump 3% in clock rate mid-packet to outscore the true byte. */
    if (bias <= -2) return s0 > s1 ? s0 : s1;
    if (bias >= 2) return s2 > s1 ? s2 : s1;
    uint32_t t = s0 > s1 ? s0 : s1;
    return s2 > t ? s2 : t;
}

/* 1 when light just before the byte stands unexplained by this hypothesis.
 * Inside a pulse train whose bit period is two observations, every pulse
 * straddles a boundary and pairing them one observation later is equally
 * consistent and has one pulse fewer. Only the edge light tells them apart. */
static inline unsigned lead_miss(const InfraredDecoder *decoder, const InfraredByteHypothesis *h)
{
    return decoder->byte_lead &&
           ir_later(h->start_earliest, decoder->byte_lead_crossing + INFRARED_INPUT_JITTER_CYCLES);
}

static inline uint32_t hyp_width(const InfraredByteHypothesis *h)
{
    return best_rate_support(0, hyp_rate_width(h, 0u), hyp_rate_width(h, 1u), hyp_rate_width(h, 2u));
}

const InfraredByteHypothesis *INFRARED_FAST_CODE
ir_framer_select_best(const InfraredDecoder *decoder)
{
    const IrFramer *f = &decoder->framer;
    if (f->hyp_count <= 1u) return &f->hyps[0];
    /* Sum fixed-baud start-time support across disjoint intervals sharing the
     * same zero_bits mask so splitting a true byte across sub-intervals never
     * under-weights it, while preventing -1.6%/+1.6% baud-mixing from inflating
     * shifted false hypotheses. */
    uint32_t w0[INFRARED_MAX_HYPOTHESES], w1[INFRARED_MAX_HYPOTHESES], w2[INFRARED_MAX_HYPOTHESES];
    for (unsigned i = 0; i < f->hyp_count; ++i) {
        w0[i] = hyp_rate_width(&f->hyps[i], 0u);
        w1[i] = hyp_rate_width(&f->hyps[i], 1u);
        w2[i] = hyp_rate_width(&f->hyps[i], 2u);
    }
    int8_t bias = f->pkt_rate_bias;
    uint32_t zb_width[INFRARED_MAX_HYPOTHESES];
    uint32_t max_w = 0;
    for (unsigned i = 0; i < f->hyp_count; ++i) {
        uint16_t zb = f->hyps[i].zero_bits;
        uint32_t s0 = 0, s1 = 0, s2 = 0;
        for (unsigned j = 0; j < f->hyp_count; ++j) {
            if (f->hyps[j].zero_bits == zb) {
                s0 += w0[j];
                s1 += w1[j];
                s2 += w2[j];
            }
        }
        uint32_t total = best_rate_support(bias, s0, s1, s2);
        zb_width[i] = total;
        if (total > max_w) max_w = total;
    }
    const InfraredByteHypothesis *best = NULL;
    uint32_t best_total = 0;
    uint32_t best_width = 0;
    unsigned best_bits = UINT32_MAX;
    for (unsigned i = 0; i < f->hyp_count; ++i) {
        const InfraredByteHypothesis *h = &f->hyps[i];
        uint32_t total = zb_width[i];
        if ((total < 280u && total * 2u < max_w) || total * 5u < max_w * 2u) {
            continue;
        }
        uint32_t w = best_rate_support(bias, w0[i], w1[i], w2[i]);
        unsigned bits = popcount16(h->zero_bits);
        if (!best || bits < best_bits ||
            (bits == best_bits &&
             (total > best_total || (total == best_total && w > best_width)))) {
            best = h;
            best_total = total;
            best_width = w;
            best_bits = bits;
        }
    }
    if (best && lead_miss(decoder, best)) {
        const InfraredByteHypothesis *alt = NULL;
        uint32_t alt_total = 0;
        for (unsigned i = 0; i < f->hyp_count; ++i) {
            const InfraredByteHypothesis *h = &f->hyps[i];
            uint32_t total = zb_width[i];
            if ((total < 280u && total * 2u < max_w) || total * 5u < max_w * 2u) continue;
            if (popcount16(h->zero_bits) == best_bits + 1u && !lead_miss(decoder, h) &&
                (!alt || total > alt_total)) {
                alt = h;
                alt_total = total;
            }
        }
        if (alt) best = alt;
    }
    return best ? best : &f->hyps[0];
}

static void INFRARED_FAST_CODE sync_envelope(InfraredDecoder *decoder)
{
    IrFramer *f = &decoder->framer;
    uint32_t ee = f->hyps[0].start_earliest;
    uint32_t ll = f->hyps[0].start_latest;
    if (f->hyp_count == 1u) {
        f->start_earliest = ee;
        f->start_latest = ll;
        f->zero_bits = f->hyps[0].zero_bits;
        return;
    }
    for (unsigned i = 1u; i < f->hyp_count; ++i) {
        if (ir_earlier(f->hyps[i].start_earliest, ee)) ee = f->hyps[i].start_earliest;
        if (ir_later(f->hyps[i].start_latest, ll)) ll = f->hyps[i].start_latest;
    }
    f->start_earliest = ee;
    f->start_latest = ll;
    f->zero_bits = ir_framer_select_best(decoder)->zero_bits;
}

static void INFRARED_FAST_CODE
insert_hyp(InfraredByteHypothesis *next, unsigned *next_count,
           uint32_t ne_hi, uint32_t ne_mid, uint32_t ne_lo,
           uint32_t nl_lo, uint32_t nl_mid, uint32_t nl_hi,
           uint32_t first_cross, uint16_t nz, uint8_t bit)
{
    for (unsigned j = 0; j < *next_count; ++j) {
        if (next[j].zero_bits == nz && next[j].last_bit == bit &&
            !ir_later(ne_hi, next[j].start_latest + 64u) &&
            !ir_later(next[j].start_earliest, nl_lo + 64u)) {
            uint32_t je_hi = next[j].start_earliest;
            uint32_t je_mid = je_hi + next[j].e_mid_off;
            uint32_t je_lo = je_hi + next[j].e_lo_off;
            uint32_t jl_lo = next[j].start_latest;
            uint32_t jl_mid = jl_lo - next[j].l_mid_off;
            uint32_t jl_hi = jl_lo - next[j].l_hi_off;
            if (ir_earlier(ne_hi, je_hi)) je_hi = ne_hi;
            if (ir_earlier(ne_mid, je_mid)) je_mid = ne_mid;
            if (ir_earlier(ne_lo, je_lo)) je_lo = ne_lo;
            if (ir_later(nl_lo, jl_lo)) jl_lo = nl_lo;
            if (ir_later(nl_mid, jl_mid)) jl_mid = nl_mid;
            if (ir_later(nl_hi, jl_hi)) jl_hi = nl_hi;
            next[j].start_earliest = je_hi;
            next[j].e_mid_off = (uint16_t)(je_mid - je_hi);
            next[j].e_lo_off = (uint16_t)(je_lo - je_hi);
            next[j].start_latest = jl_lo;
            next[j].l_mid_off = (uint16_t)(jl_lo - jl_mid);
            next[j].l_hi_off = (uint16_t)(jl_lo - jl_hi);
            if (ir_later(first_cross, next[j].last_bit_first_crossing)) {
                next[j].last_bit_first_crossing = first_cross;
            }
            next[j].last_bit_closed = false;
            return;
        }
    }
    InfraredByteHypothesis cand = {
        .start_earliest = ne_hi, .start_latest = nl_lo,
        .last_bit_first_crossing = first_cross,
        .zero_bits = nz,
        .e_lo_off = (uint16_t)(ne_lo - ne_hi),
        .e_mid_off = (uint16_t)(ne_mid - ne_hi),
        .l_mid_off = (uint16_t)(nl_lo - nl_mid),
        .l_hi_off = (uint16_t)(nl_lo - nl_hi),
        .last_bit = bit, .last_bit_closed = false
    };
    if (*next_count < INFRARED_MAX_HYPOTHESES) {
        next[(*next_count)++] = cand;
        return;
    }
    unsigned worst = 0;
    uint32_t worst_w = hyp_width(&next[0]);
    unsigned worst_bits = popcount16(next[0].zero_bits);
    for (unsigned j = 1u; j < INFRARED_MAX_HYPOTHESES; ++j) {
        uint32_t jw = hyp_width(&next[j]);
        unsigned jb = popcount16(next[j].zero_bits);
        if (jw < worst_w || (jw == worst_w && jb > worst_bits)) {
            worst = j;
            worst_w = jw;
            worst_bits = jb;
        }
    }
    uint32_t cw = hyp_width(&cand);
    unsigned cb = popcount16(nz);
    if (cw > worst_w || (cw == worst_w && cb < worst_bits)) {
        next[worst] = cand;
    }
}

static inline void INFRARED_FAST_CODE
extend_hyp(InfraredByteHypothesis *next, unsigned *next_count,
           const InfraredByteHypothesis *h, uint32_t e_obs, uint32_t l_obs,
           uint32_t first_cross, uint16_t nz, unsigned bit)
{
    uint32_t he_hi = h->start_earliest;
    uint32_t hl_lo = h->start_latest;
    uint32_t ea_hi = e_obs - bit * IR_MAXIMUM_BIT_CYCLES;
    uint32_t la_lo = l_obs - bit * IR_MINIMUM_BIT_CYCLES;
    uint32_t ne_hi = ir_later(ea_hi, he_hi) ? ea_hi : he_hi;
    uint32_t nl_lo = ir_earlier(la_lo, hl_lo) ? la_lo : hl_lo;
    if (ir_later(ne_hi, nl_lo)) return;
    uint32_t he_mid = he_hi + h->e_mid_off;
    uint32_t he_lo = he_hi + h->e_lo_off;
    uint32_t hl_mid = hl_lo - h->l_mid_off;
    uint32_t hl_hi = hl_lo - h->l_hi_off;
    uint32_t ea_mid = e_obs - bit * IR_NOMINAL_BIT_CYCLES;
    uint32_t ea_lo = e_obs - bit * IR_MINIMUM_BIT_CYCLES;
    uint32_t la_mid = l_obs - bit * IR_NOMINAL_BIT_CYCLES;
    uint32_t la_hi = l_obs - bit * IR_MAXIMUM_BIT_CYCLES;
    uint32_t ne_mid = ir_later(ea_mid, he_mid) ? ea_mid : he_mid;
    uint32_t ne_lo = ir_later(ea_lo, he_lo) ? ea_lo : he_lo;
    uint32_t nl_mid = ir_earlier(la_mid, hl_mid) ? la_mid : hl_mid;
    uint32_t nl_hi = ir_earlier(la_hi, hl_hi) ? la_hi : hl_hi;
    insert_hyp(next, next_count, ne_hi, ne_mid, ne_lo,
               nl_lo, nl_mid, nl_hi, first_cross, nz, (uint8_t)bit);
}

bool INFRARED_FAST_CODE
ir_framer_feed_lit(InfraredDecoder *decoder, uint32_t release, uint32_t crossing,
                   uint32_t same_span, uint32_t earliest_new, uint32_t earliest_same,
                   uint32_t latest, int32_t q_excess, bool is_sat)
{
    IrFramer *f = &decoder->framer;
    uint32_t e_new = earliest_new - INFRARED_PULSE_JITTER_CYCLES;
    uint32_t e_same = earliest_same - INFRARED_PULSE_JITTER_CYCLES;
    uint32_t l_obs = latest + INFRARED_PULSE_JITTER_CYCLES;

    if (!decoder->receiving_byte) {
        if ((uint32_t)(release - f->last_emit_cycle) > 48000u) {
            f->pkt_rate_bias = 0;
        }
        f->hyps[0] = (InfraredByteHypothesis){
            .start_earliest = e_new, .start_latest = l_obs,
            .last_bit_first_crossing = crossing,
            .zero_bits = 1u, .last_bit = 0u, .last_bit_closed = false
        };
        f->hyp_count = 1u;
        f->byte_peak_q = q_excess;
        f->byte_start_r_bg = decoder->r_bg;
        f->byte_saturated = is_sat;
        decoder->receiving_byte = true;
        sync_envelope(decoder);
        return true;
    }

    InfraredByteHypothesis next[INFRARED_MAX_HYPOTHESES];
    unsigned next_count = 0;
    for (unsigned hi = 0; hi < f->hyp_count; ++hi) {
        const InfraredByteHypothesis *h = &f->hyps[hi];
        if (!h->last_bit_closed &&
            (int32_t)(release - h->last_bit_first_crossing) < (int32_t)same_span) {
            extend_hyp(next, &next_count, h, e_same, l_obs,
                       h->last_bit_first_crossing, h->zero_bits, h->last_bit);
        }
        for (unsigned bit = (unsigned)h->last_bit + 1u; bit < 9u; ++bit) {
            if (ir_earlier(l_obs - bit * IR_MINIMUM_BIT_CYCLES, h->start_earliest)) break;
            if (ir_later(e_new - bit * IR_MAXIMUM_BIT_CYCLES, h->start_latest)) continue;
            extend_hyp(next, &next_count, h, e_new, l_obs,
                       crossing, (uint16_t)(h->zero_bits | (1u << bit)), bit);
        }
    }
    if (!next_count) {
        return false;
    }
    if (next_count == 1u) {
        f->hyps[0] = next[0];
    } else {
        memcpy(f->hyps, next, next_count * sizeof(next[0]));
    }
    f->hyp_count = (uint8_t)next_count;
    if (q_excess > f->byte_peak_q) f->byte_peak_q = q_excess;
    f->byte_saturated |= is_sat;
    sync_envelope(decoder);
    return true;
}

/* Enforce physical 8N1 pulse-end causality: a flat-high pulse body still active
 * at last_flat_release must lie inside its bit slot + MAX_BIT_PULSE_END_CYCLES,
 * rejecting off-baud wide-mark continuous carriers without any frequency check. */
bool INFRARED_FAST_CODE
ir_framer_constrain_pulse_end(InfraredDecoder *decoder, uint32_t last_flat_release,
                              bool saturated)
{
    IrFramer *f = &decoder->framer;
    if (!decoder->receiving_byte || !f->hyp_count) return true;
    uint32_t max_end = saturated ? MAX_SAT_PULSE_END_CYCLES : MAX_BIT_PULSE_END_CYCLES;
    unsigned kept = 0u;
    for (unsigned hi = 0; hi < f->hyp_count; ++hi) {
        InfraredByteHypothesis h = f->hyps[hi];
        uint32_t he_hi = h.start_earliest;
        uint32_t he_mid = he_hi + h.e_mid_off;
        uint32_t he_lo = he_hi + h.e_lo_off;
        uint32_t min_hi = last_flat_release - (uint32_t)h.last_bit * IR_MAXIMUM_BIT_CYCLES - max_end;
        uint32_t min_mid = last_flat_release - (uint32_t)h.last_bit * IR_NOMINAL_BIT_CYCLES - max_end;
        uint32_t min_lo = last_flat_release - (uint32_t)h.last_bit * IR_MINIMUM_BIT_CYCLES - max_end;
        if (ir_later(min_hi, he_hi)) he_hi = min_hi;
        if (ir_later(min_mid, he_mid)) he_mid = min_mid;
        if (ir_later(min_lo, he_lo)) he_lo = min_lo;
        h.start_earliest = he_hi;
        h.e_mid_off = (uint16_t)(he_mid - he_hi);
        h.e_lo_off = (uint16_t)(he_lo - he_hi);
        if (!ir_later(h.start_earliest, h.start_latest)) {
            f->hyps[kept++] = h;
        }
    }
    if (!kept) return false;
    f->hyp_count = (uint8_t)kept;
    sync_envelope(decoder);
    return true;
}

bool INFRARED_FAST_CODE
ir_framer_try_retire_early(InfraredDecoder *decoder, uint32_t crossing, uint32_t latest,
                           bool crossed_floating, InfraredDecodedByte *byte)
{
    const IrFramer *f = &decoder->framer;
    if (!decoder->receiving_byte || !f->hyp_count) return false;
    uint32_t p_lat = latest + INFRARED_PULSE_JITTER_CYCLES;
    uint32_t min_next_start = 10u * IR_MINIMUM_BIT_CYCLES - 250u;
    uint32_t min_from_latest = 9u * IR_MINIMUM_BIT_CYCLES - 200u;
    const InfraredByteHypothesis *best_ret = NULL;
    for (unsigned pass = 0; pass < 2u && !best_ret; ++pass) {
        bool elig[INFRARED_MAX_HYPOTHESES];
        uint32_t zb_width[INFRARED_MAX_HYPOTHESES];
        uint32_t max_ret_w = 0;
        for (unsigned hi = 0; hi < f->hyp_count; ++hi) {
            const InfraredByteHypothesis *h = &f->hyps[hi];
            bool ok = h->last_bit_closed &&
                (pass == 0
                    ? ((int32_t)(crossing - h->start_earliest) >= (int32_t)(10u * IR_MINIMUM_BIT_CYCLES))
                    : ((int32_t)(p_lat - h->start_earliest) >= (int32_t)min_next_start)) &&
                ((int32_t)(crossing - h->start_latest) >= (int32_t)min_from_latest);
            elig[hi] = ok;
            zb_width[hi] = 0;
        }
        for (unsigned hi = 0; hi < f->hyp_count; ++hi) {
            if (!elig[hi]) continue;
            uint16_t zb = f->hyps[hi].zero_bits;
            uint32_t s0 = 0, s1 = 0, s2 = 0;
            for (unsigned hj = 0; hj < f->hyp_count; ++hj) {
                if (elig[hj] && f->hyps[hj].zero_bits == zb) {
                    s0 += hyp_rate_width(&f->hyps[hj], 0u);
                    s1 += hyp_rate_width(&f->hyps[hj], 1u);
                    s2 += hyp_rate_width(&f->hyps[hj], 2u);
                }
            }
            uint32_t total = best_rate_support(f->pkt_rate_bias, s0, s1, s2);
            zb_width[hi] = total;
            if (total > max_ret_w) max_ret_w = total;
        }
        uint32_t best_ret_total = 0;
        uint32_t best_ret_w = 0;
        for (unsigned hi = 0; hi < f->hyp_count; ++hi) {
            if (!elig[hi]) continue;
            const InfraredByteHypothesis *h = &f->hyps[hi];
            uint32_t total = zb_width[hi];
            if ((total < 280u && total * 2u < max_ret_w) || total * 5u < max_ret_w * 2u) {
                continue;
            }
            uint32_t w = best_rate_support(f->pkt_rate_bias, hyp_rate_width(h, 0u),
                                           hyp_rate_width(h, 1u), hyp_rate_width(h, 2u));
            if (!best_ret || popcount16(h->zero_bits) < popcount16(best_ret->zero_bits) ||
                (popcount16(h->zero_bits) == popcount16(best_ret->zero_bits) &&
                 (total > best_ret_total ||
                  (total == best_ret_total && w > best_ret_w)))) {
                best_ret = h;
                best_ret_total = total;
                best_ret_w = w;
            }
        }
        if (best_ret && lead_miss(decoder, best_ret)) {
            const InfraredByteHypothesis *alt = NULL;
            uint32_t alt_total = 0;
            for (unsigned hi = 0; hi < f->hyp_count; ++hi) {
                const InfraredByteHypothesis *h = &f->hyps[hi];
                uint32_t total = zb_width[hi];
                if (!elig[hi] || (total < 280u && total * 2u < max_ret_w) || total * 5u < max_ret_w * 2u) {
                    continue;
                }
                if (popcount16(h->zero_bits) == popcount16(best_ret->zero_bits) + 1u &&
                    !lead_miss(decoder, h) && (!alt || total > alt_total)) {
                    alt = h;
                    alt_total = total;
                }
            }
            if (alt) best_ret = alt;
        }
    }
    if (!best_ret) return false;
    return ir_framer_emit(decoder, best_ret, crossing, crossed_floating, byte);
}

bool INFRARED_FAST_CODE
ir_framer_emit(InfraredDecoder *decoder, const InfraredByteHypothesis *best,
               uint32_t cycle, bool crossed_floating, InfraredDecodedByte *byte)
{
    uint32_t start_ref = best->start_earliest + (best->start_latest - best->start_earliest) / 2u;
    uint32_t est_end = start_ref + 9u * IR_NOMINAL_BIT_CYCLES + IR_NOMINAL_BIT_CYCLES / 2u;
    byte->completed_cycle = ir_earlier(est_end, cycle) ? est_end : cycle;
    byte->value = (uint8_t)(~(best->zero_bits >> 1) ^ 0xaau);
    byte->errors = 0;
    if (best->last_bit >= 5u) {
        uint32_t w0 = hyp_rate_width(best, 0u);
        uint32_t w2 = hyp_rate_width(best, 2u);
        if (w0 > w2 + 100u) {
            if (decoder->framer.pkt_rate_bias > -4) decoder->framer.pkt_rate_bias--;
        } else if (w2 > w0 + 100u) {
            if (decoder->framer.pkt_rate_bias < 4) decoder->framer.pkt_rate_bias++;
        }
    }
    decoder->framer.last_emit_cycle = byte->completed_cycle;

    int32_t r_cross = ir_crossing_rate(decoder, crossed_floating);
    int32_t rc8 = r_cross >> 8;
    if (rc8 < 1) rc8 = 1;
    int32_t peak_q = decoder->framer.byte_peak_q;
    decoder->byte_peak_depth = (__builtin_expect(peak_q >= 0 && peak_q <= IR_Q_SCALE * 4, 1))
        ? (peak_q * 4096) / rc8
        : (int32_t)(((int64_t)peak_q * 4096) / rc8);

    decoder->receiving_byte = false;
    decoder->framer.hyp_count = 0;
    decoder->framer.byte_saturated = false;
    decoder->framer.start_stalled = false;
    decoder->framer.framing_errors = 0;
    return true;
}

size_t infrared_encode_frame_width(const uint8_t *bytes, size_t length, uint32_t *symbols,
                                   size_t capacity, uint32_t pulse_ticks,
                                   uint32_t *last_pulse_tick, uint32_t *total_ticks)
{
    if (!bytes || !length || length > INFRARED_MAX_FRAME || capacity < length * 10u) {
        return 0;
    }
    if (pulse_ticks < MIN_PULSE_TICKS) pulse_ticks = MIN_PULSE_TICKS;
    if (pulse_ticks > MAX_PULSE_TICKS) pulse_ticks = MAX_PULSE_TICKS;

    size_t symbol_count = 0;
    uint32_t elapsed_ticks = 0;
    uint32_t fractional_ticks = 0;
    uint32_t last_light = 0;

    for (size_t byte_index = 0; byte_index < length; byte_index++) {
        uint32_t serial_bits = ((uint32_t)(bytes[byte_index] ^ 0xAAu) << 1) | (1u << 9);
        for (unsigned bit_index = 0; bit_index < 10u; bit_index++) {
            /* 80 MHz / 115,200 = 694 + 4/9 ticks. */
            uint32_t bit_ticks = 694u;
            fractional_ticks += 4u;
            if (fractional_ticks >= 9u) {
                fractional_ticks -= 9u;
                bit_ticks++;
            }
            if ((serial_bits & (1u << bit_index)) == 0u) {
                symbols[symbol_count++] = pulse_ticks | (1u << 15) | ((bit_ticks - pulse_ticks) << 16);
                last_light = elapsed_ticks + pulse_ticks;
            } else {
                uint32_t first_half = bit_ticks / 2u;
                symbols[symbol_count++] = first_half | ((bit_ticks - first_half) << 16);
            }
            elapsed_ticks += bit_ticks;
        }
    }

    if (last_pulse_tick) *last_pulse_tick = last_light;
    if (total_ticks) *total_ticks = elapsed_ticks;
    return symbol_count;
}

size_t infrared_encode_frame(const uint8_t *bytes, size_t length, uint32_t *symbols,
                             size_t capacity, uint32_t *last_pulse_tick, uint32_t *total_ticks)
{
    return infrared_encode_frame_width(bytes, length, symbols, capacity, 130u,
                                       last_pulse_tick, total_ticks);
}
