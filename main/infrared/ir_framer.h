#ifndef STICKWALKER_IR_FRAMER_H
#define STICKWALKER_IR_FRAMER_H

#include "infrared_decoder.h"

static inline bool ir_earlier(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static inline bool ir_later(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

void ir_framer_reset(InfraredDecoder *decoder);
void ir_framer_close_bits(InfraredDecoder *decoder);
const InfraredByteHypothesis *ir_framer_select_best(const InfraredDecoder *decoder);
bool ir_framer_feed_lit(InfraredDecoder *decoder, uint32_t release, uint32_t crossing,
                        uint32_t same_span, uint32_t earliest_new, uint32_t earliest_same,
                        uint32_t latest, int32_t q_excess, bool is_sat);
bool ir_framer_constrain_pulse_end(InfraredDecoder *decoder, uint32_t last_flat_release,
                                   bool saturated);
bool ir_framer_try_retire_early(InfraredDecoder *decoder, uint32_t crossing, uint32_t latest,
                                bool crossed_floating, InfraredDecodedByte *byte);
bool ir_framer_emit(InfraredDecoder *decoder, const InfraredByteHypothesis *best,
                    uint32_t cycle, bool crossed_floating, InfraredDecodedByte *byte);

#endif
