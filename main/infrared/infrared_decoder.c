#include "infrared_decoder.h"
#include "ir_physics.h"
#include "infrared.h"

#include <string.h>
#ifdef IR_REFINE_DEBUG
#include <stdio.h>
#endif

/* Turns sampler readings into 8N1 bytes. docs/infrared-receiver.md gives the
 * physics; in short:
 *
 * A reading says the pad collected one trip charge between its release and its
 * crossing: photocharge plus, while the pad was pulled down, the pull-down's
 * charge. Taking the pull-down's share out leaves the photocharge q the reading
 * collected over its duration d.
 *
 * A byte is ten bit slots of T = 2083 cycles (115200 baud, within IrDA's
 * 0.87%). A slot holding a 0 starts with a pulse of light; a slot holding a 1
 * is dark. The start slot is a 0, the stop slot a 1, and the slot before the
 * start is dark too. Every pulse of a byte comes from the same emitter at the
 * same distance, so lit slots carry nearly the same charge (classify() says
 * how they differ).
 *
 * The scan follows the background between bytes and looks for a start: a
 * reading, or two neighbours, with more charge than the background explains.
 * Once readings through the stop slot have arrived, the decision lays a slot
 * lattice over them. Each slot opens a pulse window at its onset; the rest of
 * the slot is its flank. A reading that touches a pulse window gives that slot
 * its charge (split by time between two pulse windows it spans); a reading
 * wholly in a flank measures the background there.
 * A slot's evidence is its pulse window's charge over the background, which
 * the byte's dark flanks measure. Light in a flank beyond the background is
 * light where the byte has none. */

#ifndef BIT_MIN_CYCLES
#define BIT_MIN_CYCLES 2060
#endif
#ifndef BIT_MAX_CYCLES
#define BIT_MAX_CYCLES 2107
#endif

enum {
    RING_MASK = INFRARED_READING_RING - 1u,
    /* Bit periods: 115200 baud within IrDA's +-0.87% (2065 to 2101 cycles),
     * and a quarter percent more for the lattice's own estimate. Remote
     * controls' carriers fall off this grid: 56 kHz pulses every two slots of
     * 2143 cycles, 40 kHz every three of 2000, 36 kHz every 3.2 slots. */
    BIT_MIN = BIT_MIN_CYCLES,
    BIT_NOMINAL = 2083,
    BIT_MAX = BIT_MAX_CYCLES,
    /* A pulse lasts at most 535 cycles; with a strong diode's tail its light
     * stays over the start threshold for up to 900. A lit run lasting longer
     * than that is background: the light that lit one reading lights no
     * reading that begins more than 900 cycles after the first ended, however
     * long the readings (a slow pad's last 950 cycles in the dark). A burst
     * of light that lasts longer than a pulse but ends within two bits is
     * another emitter (a remote control's carrier runs 1071 to 1667 cycles on
     * and repeats), where a lamp's level holds; for the next two milliseconds
     * (a remote's mark and space) a lone pulse may be its last, so a packet's
     * first byte then needs two lit slots. */
    LONGEST_PULSE = 535,
    LONGEST_LIGHT = 900,
    SAMPLER_DEAD_MAX = 160, /* the most a reading's release follows the last crossing, but for a stall */
    FOREIGN_SPAN = 2 * 2083,
    FOREIGN_HOLD = 480000,
    /* A crossing this far past the release is inside a polling loop. */
    IN_LOOP_MIN = 16,
    LAST_POLL_MAX = 5,
    /* The sampler's poll: a crossing placed mid-poll is off by up to half. */
    POLL_CYCLES = 2,
    /* Startup readings to learn the noise from before framing, without a
     * measure_noise() call. */
    UNCALIBRATED_SAMPLES = 512
};

#define NO_PREVIOUS INT32_MIN

#ifdef IR_DECODER_TRACE
/* Host replay only (e2e/ir_replay.py): sees each reading as it is scanned and
 * each lattice the decoder settles on. */
void IR_DECODER_TRACE(const InfraredDecoder *decoder, const IrReading *r, int32_t background,
                      int32_t excess);
void IR_LATTICE_TRACE(const InfraredDecoder *decoder, uint32_t t0, int32_t period,
                      const int32_t *excess, int32_t amplitude, int verdict);
#endif

#ifdef IR_DECODER_COST
/* Host replay only: work counted by kind (see e2e/ir_replay.py's cost line). */
extern unsigned long long IR_DECODER_COST[6];
#define COST(kind, n) (IR_DECODER_COST[kind] += (n))
#else
#define COST(kind, n) ((void)0)
#endif
/* A measurement build keeps the decision's steps apart, so the census can
 * price each. */
#ifdef IR_DECODER_COST
#define PRICED __attribute__((noinline))
#else
#define PRICED
#endif
enum { COST_READINGS, COST_DECIDES, COST_FITS, COST_VISITS, COST_TRACKED, COST_TRACKED_FITS };

static inline IrReading *slot(InfraredDecoder *d, uint32_t index)
{
    return &d->ring[index & RING_MASK];
}

static void reset_ring(InfraredDecoder *decoder)
{
    decoder->restarted = true;
    decoder->pushed = 0;
    decoder->scanned = 0;
    decoder->pending = false;
    decoder->prev_s = NO_PREVIOUS;
    decoder->x1 = decoder->x2 = 0;
    decoder->run_sign = 0;
    decoder->noise_pending_valid = false;
    decoder->prev_quiet = false;
    decoder->track_valid = false;
    decoder->resync = false;
    decoder->lone_valid = false;
}

void infrared_decoder_init(InfraredDecoder *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
    decoder->q_v_allow = IR_MIN_CHARGE_THRESHOLD;
    decoder->slot_allow = IR_MIN_CHARGE_THRESHOLD;
    decoder->scan_thresh = IR_MIN_CHARGE_THRESHOLD + (IR_MIN_CHARGE_THRESHOLD >> 1);
    decoder->prev_s = NO_PREVIOUS;
}

void infrared_decoder_set_pad_probe(InfraredDecoder *decoder, uint32_t floating_blocks,
                                    uint16_t probe_dur, uint16_t probe_flt)
{
    decoder->direct_pulled = (floating_blocks == 0u);
    decoder->floating_blocks = (uint16_t)floating_blocks;
    decoder->probe_dur = probe_dur;
    decoder->probe_flt = probe_flt;
}

/* Readings carry their own window; the decoder notices a change in-band. */
void infrared_decoder_set_window(InfraredDecoder *decoder, uint32_t floating_blocks)
{
    decoder->direct_pulled = (floating_blocks == 0u);
}

void infrared_decoder_rearm(InfraredDecoder *decoder)
{
    reset_ring(decoder);
}

/* ---- Noise floors ----------------------------------------------------------
 * Quiet excess is noise: supply ripple on the trip charge, comparator noise,
 * poll timing as core 0's activity delays core 1's polls, flicker. A floor
 * clears its 99.9th percentile with a factor of two (a real StickS3 after a
 * transfer shows q99 ~300, q99.9 ~1400 and a maximum ~2300 over 6600 quiet
 * readings: the 99th percentile alone would let the tail through).
 * Two floors follow the quiet line from startup on, because the noise moves:
 * one for a reading's excess (the scan's start), one for three neighbours'
 * (a slot's charge, which a pulse window gathers from two to four readings).
 * Each follower (in 1/64 charge) steps up 4000 on a value above it and down 4
 * on one below, so it settles where 0.1% of values exceed it.
 * Only the quiet line feeds them: an unlit reading more than a bit after the
 * last lit one (QUIET_AFTER_LIT), fed once the reading after it is unlit too. Readings at a
 * pulse's edges hold sub-threshold signal; fed, they ratchet the floor up
 * until it swallows the signal.
 * They take a reading at most every NOISE_SPACING cycles: the noise is a
 * matter of time, not of how fast the light trips the pad, and in daylight,
 * where readings come every ~250 cycles, the decoder has ~85 instructions a
 * reading and four followers cost ~50. A dark reading is longer than that.
 */

enum { NOISE_FRAC_BITS = 6, NOISE_STEP_UP = 4000, BG_CLIP_MIN = 256, QUIET_AFTER_LIT = BIT_MAX, NOISE_SPACING = 512 };
/* A sender may idle up to 160 us between bytes (the falsifier's draw). A
 * start later than two idles and a byte after a packet's last byte begins
 * another packet: a byte whose start the scan missed can lie between (joint
 * #792: bytes 38,000 apart, the one after the missed byte 45,500 after the
 * last, past 20 bits, and taken as a new packet's first). Past 20 bits only
 * a start with the packet's light goes on in it (decide()): each start in
 * the packet takes tracked fits, and the noise's after every packet stalled
 * CPU0 8 ms in daylight. */
enum { IDLE_MAX = 160 * (INFRARED_CPU_HZ / 1000000), PACKET_GAP = 2 * IDLE_MAX + 10 * BIT_MAX, PACKET_QUIET = 20 * BIT_MAX };

static inline int32_t floor_of(int32_t q999)
{
    int32_t floor = 2 * (q999 >> NOISE_FRAC_BITS) + 512;
    if (floor < IR_MIN_CHARGE_THRESHOLD) floor = IR_MIN_CHARGE_THRESHOLD;
    if (floor > IR_Q_SCALE / 2) floor = IR_Q_SCALE / 2;
    return floor;
}

/* The bright side's quantile, as far as the dark side vouches for it. */
static inline int32_t vouched(int32_t bright, int32_t dark)
{
    const int32_t cap = 2 * dark + (IR_MIN_CHARGE_THRESHOLD << NOISE_FRAC_BITS);
    if (bright > cap) bright = cap;
    return bright > dark ? bright : dark;
}

static inline void set_floor(InfraredDecoder *decoder)
{
    if (decoder->quiet_d) {
        int32_t c = decoder->noise_q999 >> NOISE_FRAC_BITS;
        if (c < BG_CLIP_MIN) c = BG_CLIP_MIN;
        decoder->bg_clip = (c << 8) / (int32_t)decoder->quiet_d;
        decoder->hw_inv = (128 << 8) / (int32_t)decoder->quiet_d;
    } else {
        decoder->bg_clip = INT32_MAX / 2;
        decoder->hw_inv = 0;
    }
    decoder->q_v_allow = floor_of(vouched(decoder->noise_b999, decoder->noise_q999));
    decoder->slot_allow = floor_of(vouched(decoder->noise_sb999, decoder->noise_s999));
    decoder->scan_thresh = decoder->q_v_allow + (decoder->q_v_allow >> 1);
    decoder->floor_age = 0;
}

static inline int32_t follow_quantile(int32_t q, int32_t value)
{
    if (value > (q >> NOISE_FRAC_BITS)) return q + NOISE_STEP_UP;
    return q > 4 ? q - 4 : 0;
}

/* The quantiles move up by a large step and down by a small one. The floors
 * follow an upward step at once; downward they fall 2 charge units per 16
 * readings, so recomputing them every 16 readings loses nothing. */
static void learn_path(InfraredDecoder *decoder, int p, int32_t x_raw);

static inline void feed_noise(InfraredDecoder *decoder)
{
    int32_t q = decoder->noise_q999, sq = decoder->noise_s999;
    int32_t b = decoder->noise_b999, sb = decoder->noise_sb999;
    const int32_t x = decoder->noise_x, sx = decoder->noise_sx, slack = decoder->noise_slack;
    int32_t nq = follow_quantile(q, -(x + slack));
    int32_t ns = follow_quantile(sq, -(sx + 3 * slack));
    int32_t nb = follow_quantile(b, x);
    int32_t nsb = follow_quantile(sb, sx);
    decoder->noise_q999 = nq;
    decoder->noise_s999 = ns;
    decoder->noise_b999 = nb;
    decoder->noise_sb999 = nsb;
    if (nq > q || ns > sq || nb > b || nsb > sb || ++decoder->floor_age >= 16u) {
        /* The paths learn from the reading the floors took when they are
         * recomputed, and halfway between, every eighth feed in steady light: the staircase
         * holds for many packets, and learned more often the paths cost
         * daylight's scan more than CPU0 has left. */
        learn_path(decoder, decoder->noise_path, x + decoder->path_off[decoder->noise_path]);
        set_floor(decoder);
    } else if (decoder->floor_age == 8u) {
        learn_path(decoder, decoder->noise_path, x + decoder->path_off[decoder->noise_path]);
    }
}

/* What the most light a reading's poll gap allows adds to its excess x, the
 * least (darker() below). */
static inline int32_t most_light_slack(const IrReading *r, int32_t bg)
{
    return 2 * r->u + (bg > 0 ? (int32_t)(((int64_t)bg * r->gap) >> 8) : 0);
}

/* A quiet reading after the reading before it was fed: the background may
 * follow it, and the noise takes it once the next shows no start. */
static inline __attribute__((always_inline)) void arm_noise(InfraredDecoder *decoder, uint32_t release,
                                                            int32_t x, int32_t sx, int32_t slack, uint8_t path)
{
    if (decoder->lit_seen && (uint32_t)(release - decoder->last_lit_crossing) <= QUIET_AFTER_LIT) return;
    decoder->prev_quiet = true;
    if ((uint32_t)(release - decoder->noise_fed) < NOISE_SPACING) return;
    /* Inside a packet a reading with light in it may hold part of a pulse:
     * the edge of one the sampler's dead time split, or a byte the decoder
     * lost. Fed, a 5.5 uA packet's partial pulses raised the scan's
     * threshold from 5,400 to 15,000 over the packet, until the two halves
     * of a split start summed 25 under it. Its dark readings still teach the
     * floors (a ramp, the staircase's lower class). */
    if (x > 0 && decoder->track_valid && (int32_t)(release - decoder->track_end) < PACKET_QUIET) return;
    /* A byte's flanks hand on a level that holds its pulses' tails; after
     * the packet the light falls back to the room's, and the background,
     * whose step the clip holds to the noise, takes thousands of cycles to
     * follow. Its relaxation is not noise: fed, it raised the slot floor
     * turn by turn (2600 to 12400 over eight turns of hand-wobble) until
     * it reached the signal. The noise learns again from the first reading
     * back within the floors' own 99.9th percentiles, the first one of
     * steady light. */
    if (__builtin_expect(decoder->bg_settling, 0)) {
        if (-(x + slack) > (decoder->noise_q999 >> NOISE_FRAC_BITS) || x > (decoder->noise_b999 >> NOISE_FRAC_BITS))
            return;
        decoder->bg_settling = false;
    }
    decoder->noise_fed = release;
    decoder->noise_x = x;
    decoder->noise_sx = sx;
    decoder->noise_slack = slack;
    decoder->noise_path = path;
    decoder->noise_pending_valid = true;
}

/* A reading darker than the band is the light stepping down (a lamp off, a
 * burst's end under a background that still holds it), not noise: like a lit
 * one, it feeds neither side. */
static inline void observe_noise(InfraredDecoder *decoder, const IrReading *r, int32_t excess,
                                 int32_t slot_excess, bool lit, bool darker_level)
{
    if (lit) {
        decoder->noise_pending_valid = false;
        decoder->prev_quiet = false;
        decoder->lit_seen = true;
        decoder->last_lit_crossing = r->crossing;
        return;
    }
    if (decoder->noise_pending_valid) feed_noise(decoder);
    decoder->noise_pending_valid = false;
    decoder->prev_quiet = false;
    if (darker_level) return;
    arm_noise(decoder, r->release, excess, slot_excess, most_light_slack(r, decoder->r_bg), r->path);
}

/* ---- Photometry ------------------------------------------------------------
 * The pad crossed somewhere in the poll gap before the sampler saw it: place
 * the crossing mid-gap, where the error is at most half the gap either way. A
 * reading that crossed while floating collected exactly one trip charge of
 * light. One pulled for p cycles collected the trip charge less the
 * pull-down's r_pd * p. */
static inline int32_t reading_rate(int32_t q, int32_t d)
{
    /* |q| stays within a few trip charges, so q * 256 fits 32 bits and the
     * processor's own divider serves. */
    return (q * 256) / d;
}

/* The background's charge over a reading: its rate over the duration, and,
 * when the light is positive, half the poll gap the crossing may lie in. */
static inline int32_t background_charge(int32_t bg, int32_t d, int32_t gap)
{
    if (bg > 0) return (int32_t)(((int64_t)bg * (2 * d + gap)) >> 9);
    return ir_mul_shr8(bg, d);
}

static inline __attribute__((always_inline)) IrReading *
push(InfraredDecoder *restrict decoder, const InfraredObservation *restrict obs)
{
    /* Everything is read before the reading is written: the ring's stores
     * cannot change the observation or the pad. */
    const uint32_t end = obs->end_cycle;
    const int32_t dur = obs->duration;
    const uint32_t flt = obs->floating_cycles;
    const uint32_t blocks = obs->floating_blocks;
    const int32_t r_pd = decoder->r_pd;
    const uint32_t k = decoder->pushed;
    uint32_t release = end - (uint32_t)dur;
    int32_t q = IR_Q_SCALE;
    int32_t u = 0;
    int32_t d;
    int32_t gap = obs->sample_gap_cycles;
    uint32_t path = 1u;
    const uint32_t more = ((uint32_t)obs->flags & INFRARED_OBSERVATION_TRIPS_MASK) >> INFRARED_OBSERVATION_TRIPS_SHIFT;
    if (more != 0u) {
        /* Merged trips, every one crossing while floating: n trip charges,
         * collected while the pad was released, each trip's crossing mid its
         * own poll gap. Between trips the pad recharges blind; light then is
         * not seen, so the reading is what was: n trip charges over the
         * released time, placed mid its span. The sum of gaps holds each
         * trip's last poll and every stall in its loop. A stall is rare and
         * leaves each crossing within its own last poll, so at most one trip's
         * poll exceeds the stall-free three cycles, by at most LAST_POLL_MAX's
         * two. In steady light the trips cross at one phase of their polls,
         * so their errors add, not cancel: the reading keeps the sum. Kept
         * as one trip's, two merged trips on a fast pad at 8 uA stepped
         * between 73 and 77 cycles, 6,900 apart, against a reading floor of
         * two cycles' light, and inside a packet the common class read lit:
         * it taught neither the background nor the floors, and two such
         * readings made a start. */
        const int32_t n = (int32_t)more + 1;
        if (gap > (n - 1) * (LAST_POLL_MAX - 2) + LAST_POLL_MAX) gap = (n - 1) * (LAST_POLL_MAX - 2) + LAST_POLL_MAX;
        int32_t span = dur - IR_TRAIL_CYCLES - gap / (2 * n);
        d = (int32_t)flt - n * IR_TRAIL_CYCLES - (gap >> 1);
        if (d < 6 * n) d = 6 * n;
        if (span < d) span = d;
        release += (uint32_t)((span - d) >> 1);
        q = n * IR_Q_SCALE;
        path = more >= 2u ? 3u : 2u;
        if (gap < 2) gap = 2;
    } else {
        int32_t d_hi = dur - IR_TRAIL_CYCLES;
#ifndef IR_DECODER_REFERENCE
        if (__builtin_expect(gap <= LAST_POLL_MAX && d_hi >= LAST_POLL_MAX + 3, 1)) {
            /* An unstalled poll: none of the limits below can apply. */
            if (gap < 2) gap = 2;
        } else
#endif
        {
            if (d_hi < 6) d_hi = 6;
            if (gap < 2) gap = 2;
            /* infrared_measure.S reports, for a crossing inside a polling loop, the
             * loop's minimum gap plus every stall in the loop, since it cannot know
             * which poll a stall delayed. The crossing lies only within the last
             * poll's interval: two cycles plus at most three of stall. A crossing at
             * the first read or at the pull-down switch reports the true interval
             * since the cycle before, and keeps it. */
            bool first_read = d_hi - gap < IN_LOOP_MIN;
            bool at_switch = blocks != 0u && flt != 0u && d_hi - (int32_t)flt <= gap + 4;
            if (!first_read && !at_switch && gap > LAST_POLL_MAX) gap = LAST_POLL_MAX;
            if (gap > d_hi - 3) gap = d_hi - 3;
        }
        d = d_hi - (gap >> 1);
        if (blocks == 0u || flt != 0u) {
            /* Pulled for p cycles at the crossing placed mid-gap; at the gap's
             * end, half a gap more, but never more than the pad was pulled by
             * then: a crossing just after the pull-down switch (a stalled poll
             * straddling it, 29 cycles) was pulled a cycle at most, and charging
             * it half the gap of pull-down took 7000 off a lit reading. */
            int32_t p = d - (int32_t)flt;
            if (p > 0) {
                path = 0u;
                q = IR_Q_SCALE - ir_mul_shr8(r_pd, p);
                u = ir_mul_shr8(r_pd, gap) >> 1;
            } else if (p + (gap >> 1) > 0) {
                u = ir_mul_shr8(r_pd, p + (gap >> 1));
            }
        }
    }
    decoder->pushed = k + 1u;
    IrReading *r = &decoder->ring[k & RING_MASK];
    r->release = release;
    r->crossing = release + (uint32_t)d;
    r->q = q;
    r->u = u;
    r->gap = (uint16_t)gap;
    r->path = (uint8_t)path;
#ifdef IR_DECODER_TRACE
    IR_DECODER_TRACE(decoder, r, decoder->r_bg, q - ir_mul_shr8(decoder->r_bg, d));
#endif
    return r;
}

/* ---- The scan ----------------------------------------------------------------
 * Between bytes the background is the light rate of unlit readings, followed
 * with a time constant of eight readings. A level that holds longer than any
 * pulse is background too: a lamp switching, a PWM dimmer's edge.
 * A byte may start at a reading whose excess, alone or with the reading before
 * it (a pulse split across two), clears one and a half noise floors, where the
 * reading before did not. The excess is the least the poll gap allows: a
 * stalled poll does not read as light. */

/* The background follows a quiet reading one reading late, once the reading
 * after it shows that it began no start: half a pulse split across two
 * readings stays under the start threshold, and followed at once it would lift
 * the background by an eighth of its light, which the other half then loses
 * twice over. The noise floors wait for the next reading the same way. */
/* The background follows the quiet readings' rate and its trend. A lamp on
 * the mains swings the light through its whole range each half cycle: under
 * a fully modulated 20 uA lamp the light moves ~0.3% a reading, and a plain
 * follower lagging ~16 readings then misreads every quiet reading by ~2000,
 * enough to hide a 5 uA pulse. Following the trend as well (an alpha-beta
 * tracker, alpha 1/8 and beta 1/256: overdamped, so the trend adds little
 * noise of its own) leaves no lag on a ramp.
 * A pulse under the threshold is quiet too, and a packet's pulses lifted a
 * follower of the mean eightfold over a 0.1 uA room as a peer approached, so
 * every quiet reading fell short of it and taught the floors the shortfall.
 * Light never darkens: the background is the dark readings' level. A reading
 * moves it at most the dark side's 99.9th percentile of rate either way
 * (bg_clip, at least BG_CLIP_MIN of charge), which leaves noise unbiased and
 * gives a pulse no more weight than noise: pulses in a third of the readings
 * then hold it ~0.4 of a clip high, and that shortfall in the dark side feeds
 * the clip back at that gain. Ramps ride on the trend, and steps on the level
 * rule in scan_slow().
 * A pulled reading may also disagree by half the range its poll allows: the
 * polls after the pull-down switch sit at fixed times from it, and the pull
 * is several times the light, so at one light every pulled reading crosses
 * at the same poll. Where the light sits at a poll's edge, readings either
 * side alternate, 3000 apart in charge (a slow pad in a 1.5 uA room turning
 * to daylight), and the dark side, which never sees the shortfall, would
 * clip the minority as if it were light. A floating crossing's poll moves
 * against the release from reading to reading, so its quantization averages
 * out and takes no allowance. Like the noise floors, it skips the readings within a
 * bit of a lit one, whose edges hold light: inside a packet each byte's dark
 * flanks hand it on. */
static inline __attribute__((always_inline)) void follow_background(InfraredDecoder *decoder, int32_t bg,
                                                                    int32_t rate, int32_t hw)
{
    const int32_t predicted = bg + (decoder->r_trend >> 4);
    int32_t e = rate - predicted;
    const int32_t clip = decoder->bg_clip > hw ? decoder->bg_clip : hw;
    if (e > clip) e = clip;
    if (e < -clip) e = -clip;
    decoder->r_bg = predicted + (e >> 3);
    decoder->r_trend += e >> 4;
}

static inline void set_background(InfraredDecoder *decoder, int32_t rate)
{
    decoder->r_bg = rate;
    decoder->r_trend = 0;
}

/* A path's offset belongs to the light it was learned in: a trip's length
 * against the poll sets its class. New light (a level, a capture after a
 * gap) learns them afresh: kept, a remote's carrier taught offsets that cost
 * the packet after it. */
static inline void forget_paths(InfraredDecoder *decoder)
{
    memset(decoder->path_n, 0, sizeof(decoder->path_n));
    memset(decoder->path_w, 0, sizeof(decoder->path_w));
    memset(decoder->path_off, 0, sizeof(decoder->path_off));
    decoder->path_ref = 0;
}

static inline void follow_quiet(InfraredDecoder *decoder)
{
    follow_background(decoder, decoder->r_bg, decoder->quiet_rate, decoder->quiet_hw);
}

/* x is the least light the poll gap allows, the crossing at the gap's end: a
 * reading is lit only if even that clears the threshold. It is darker than
 * the background only if the most light the gap allows, the crossing at the
 * gap's start, is darker too: a gap's background charge more, and on a pulled
 * pad a gap's pull-down less (2u). Where a reading lasts a few dozen cycles,
 * half a poll gap is more than the noise; on a pulled pad a poll is ~500. */
/* The most a reading's excess moves in steady light by its polls alone: the
 * pull-down's poll (2u), and the loop's, up to LAST_POLL_MAX cycles of the
 * background's charge. In steady light every reading trips at the same poll,
 * so a few millivolts move every reading across one step together: the
 * rail's ripple (27 kHz) moved merged readings from 69 cycles to 65 for half
 * its period, a level longer than any pulse and shorter than two bits, x
 * 4,500 by a threshold of 3,400. Light past it is light. */
static inline int32_t poll_step(const InfraredDecoder *decoder, const IrReading *r)
{
    return 2 * r->u + ir_mul_shr8(decoder->r_bg, LAST_POLL_MAX);
}

static inline bool darker(int32_t x, int32_t slack, int32_t thresh)
{
    return x + slack < -thresh;
}

static bool __attribute__((noinline)) scan_slow(InfraredDecoder *decoder, IrReading *r, int32_t x)
{
    const bool quiet_before = decoder->prev_quiet;
    int32_t d = (int32_t)(r->crossing - r->release);
    int32_t thresh = decoder->scan_thresh;
    bool lit = x > thresh;
    int32_t xp = decoder->x1;
    int32_t s = (xp > 0 && x > 0) ? x + xp : x;
    int32_t s3 = x + xp + decoder->x2;
    /* A level held longer than any pulse's light, or darker than the
     * background twice running, is background: take it as the background
     * from here. */
    int8_t sign = lit ? 1 : (darker(x, most_light_slack(r, decoder->r_bg), thresh) ? -1 : 0);
    bool level = false;
    if (__builtin_expect(sign != decoder->run_sign, 0)) {
        decoder->run_sign = sign;
        decoder->run_crossing = r->crossing;
    }
    /* No pulse darkens a reading, so a darker level need not outlast a
     * pulse's light: it is one once it holds for a pulse's length (a late
     * poll, a transmission's supply transient, pass faster). */
    if (__builtin_expect(sign && (int32_t)((sign < 0 ? r->crossing : r->release) - decoder->run_crossing) >
                                     (sign < 0 ? LONGEST_PULSE : LONGEST_LIGHT),
                         0)) {
        int32_t rate = reading_rate(r->q, d);
        if (sign > 0) {
            decoder->bright_since = decoder->run_crossing;
            /* An emitter's light, past a poll's step; a remote's carrier is
             * still on here. */
            decoder->bright_valid = x - poll_step(decoder, r) > thresh;
        } else if (decoder->bright_valid &&
                   (int32_t)(decoder->run_crossing - decoder->bright_since) < FOREIGN_SPAN) {
            decoder->foreign_until = r->crossing + FOREIGN_HOLD;
            decoder->foreign_seen = true;
            decoder->bright_valid = false;
        } else {
            decoder->bright_valid = false;
        }
        set_background(decoder, rate);
        forget_paths(decoder);
        decoder->run_sign = 0;
        x = r->q - r->u - background_charge(rate, d, r->gap);
        lit = false;
        level = true;
        s = x;
        s3 = x;
    }
    r->x = x;
    decoder->x2 = xp;
    /* A reading darker than the band carries no shortfall into its
     * neighbours' slot sums: starts look only at light, and the noise
     * learns from the band. */
    decoder->x1 = (!level && sign < 0) ? 0 : x;
    observe_noise(decoder, r, x, s3, lit, !level && sign < 0);
    if (__builtin_expect(decoder->resync, 0)) {
        if (lit && x - poll_step(decoder, r) > thresh) decoder->resync_until = r->crossing + 10u * BIT_MAX;
        if ((int32_t)(r->release - decoder->resync_until) > 0) decoder->resync = false;
    }
    bool start = decoder->background_ready && !decoder->resync && s > thresh &&
                 (decoder->prev_s == NO_PREVIOUS || decoder->prev_s <= thresh);
    if (!level && !(s > thresh && decoder->prev_s <= thresh) && decoder->prev_s != NO_PREVIOUS &&
        xp <= thresh && quiet_before) {
        follow_quiet(decoder);
    }
    decoder->quiet_rate = reading_rate(r->q, d);
    decoder->quiet_hw = (2 * r->u * decoder->hw_inv) >> 8;
    decoder->prev_s = s;
    if (__builtin_expect(!decoder->background_ready, 0)) {
        if (!decoder->measuring && ++decoder->noise_count >= UNCALIBRATED_SAMPLES) {
            decoder->background_ready = true;
        }
    }
    return start;
}

/* Most readings between bytes are quiet: within the noise band, with no run
 * of light or dark open and the background settled. For those the scan only
 * follows the background and the noise and tests for a start; scan_slow()
 * does the rest. */
/* A reading's path through the sampler: pulled, or how many trips it merged.
 * In steady light each path's polls sit at their own phase: at 150 uA a trip
 * lasts ~24 cycles against a 2-3 cycle poll, and one-, two- and three-trip
 * readings read 25, 24.5 and 23 cycles a trip. The background follows the
 * common path, so a run of another path reads as light, 9,000-15,000 of it at
 * 150 uA with none there, and framed first bytes (joint #890, #632, #816).
 * Each path's quiet readings teach its own mean; once it and the path most
 * quiet readings take (the one the background follows) have learned, a
 * reading is measured by its path's offset from that one. Measured from the
 * mean of all paths instead, the pulled readings' poll allowance moved the
 * lone ones, and the dark journeys lost packets (pair-synthetic 374 to 298
 * replies). */
enum { PATH_LEARNED = 4 };

/* One quiet reading of path p, its excess x_raw: its mean, its share, which
 * path holds the most, and every path's offset from that one. */
static void learn_path(InfraredDecoder *decoder, int p, int32_t x_raw)
{
    if (decoder->path_n[p] == 0) decoder->path_x[p] = x_raw;
    else decoder->path_x[p] += (x_raw - decoder->path_x[p]) >> 3;
    if (decoder->path_n[p] < 255) decoder->path_n[p]++;
    for (int i = 0; i < 4; ++i) decoder->path_w[i] -= decoder->path_w[i] >> 4;
    decoder->path_w[p] += 4095;
    if (decoder->path_w[p] > decoder->path_w[decoder->path_ref]) decoder->path_ref = (uint8_t)p;
    /* A path's offset is its polls' class: at most a poll of background a
     * trip. More is light, which the path follows: under a lamp's 120 Hz
     * swing the dim phase takes fewer trips a reading, and offsets learned
     * across the swing (6.5 uA, a 10% flicker) took the swing for classes
     * and lost a packet. */
    const int ref = decoder->path_ref;
    const int32_t poll = decoder->r_bg > 0 ? (int32_t)(((int64_t)decoder->r_bg * LAST_POLL_MAX) >> 8) : 0;
    for (int i = 0; i < 4; ++i) {
        int32_t off = 0;
        if (i != ref && decoder->path_n[i] >= PATH_LEARNED && decoder->path_n[ref] >= PATH_LEARNED) {
            const int32_t bound = (i > ref ? (i > 1 ? i : 1) : (ref > 1 ? ref : 1)) * poll;
            off = decoder->path_x[i] - decoder->path_x[ref];
            if (off > bound) off = bound;
            if (off < -bound) off = -bound;
        }
        decoder->path_off[i] = off;
    }
}

static inline __attribute__((always_inline)) bool scan_one(InfraredDecoder *restrict decoder, IrReading *r)
{
    const uint32_t release = r->release, crossing = r->crossing;
    const int32_t d = (int32_t)(crossing - release);
    const int32_t q = r->q;
    const int32_t bg = decoder->r_bg;
    const int32_t off = decoder->path_off[r->path];
    const int32_t thresh = decoder->scan_thresh;
    decoder->settled_cycle = crossing;
    const int32_t slack = most_light_slack(r, bg);
    /* A reading quiet as it stands needs no path's offset; one that is not
     * may be only its path's class. Taken only then, the offsets cost the
     * common reading nothing: in daylight the scan has little to spare. */
    const int32_t x = q - r->u - off - background_charge(bg, d, r->gap);
    if (__builtin_expect(x <= thresh && !darker(x, slack, thresh) && decoder->run_sign == 0 &&
                         decoder->background_ready && !decoder->resync, 1)) {
        const int32_t xp = decoder->x1;
        decoder->quiet_d = (uint16_t)d;
        r->x = x;
        const bool quiet_before = decoder->prev_quiet;
        if (decoder->noise_pending_valid) {
            feed_noise(decoder);
            decoder->noise_pending_valid = false;
        }
        decoder->prev_quiet = false;
        arm_noise(decoder, release, x, x + xp + decoder->x2, slack, r->path);
        decoder->x2 = xp;
        decoder->x1 = x;
        int32_t s = (xp > 0 && x > 0) ? x + xp : x;
        const int32_t ps = decoder->prev_s;
        bool start = s > thresh && ps <= thresh;
        if (!start && ps != NO_PREVIOUS && xp <= thresh && quiet_before)
            follow_background(decoder, bg, decoder->quiet_rate, decoder->quiet_hw);
        decoder->quiet_rate = reading_rate(q, d);
        decoder->quiet_hw = (2 * r->u * decoder->hw_inv) >> 8;
        decoder->prev_s = s;
        return start;
    }
    return scan_slow(decoder, r, x);
}

/* ---- The lattice -------------------------------------------------------------
 * A lattice is an onset t0, a bit period T and a pulse window W. Slot k
 * (k = -1 for the slot before the start through 9 for the stop) has onset
 * c_k = t0 + k T; its pulse window opens LEAD before the onset and runs W, and
 * its flank runs from there to the next slot's window. The sweep covers the
 * flank before slot -1 through the stop slot's flank: windows F_-2, then
 * P_k, F_k for each slot.
 *
 * The pulse window holds the pulse, its edge jitter and most of the diode's
 * tail. How long it must be belongs to the transmitter (390 cycles for a Stick,
 * longer for some drivers, saturation recovery on strong light), so the
 * packet's first byte chooses it from WINDOWS.
 *
 * Charges are in trip charges (IR_Q_SCALE), rates in IR_Q_SCALE / 256 per
 * cycle, the units of reading_rate(); a rate r over d cycles is
 * ir_mul_shr8(r, d) of charge. Everything here is integer: a byte must cost
 * a few thousand instructions, and the processor divides floats in software. */

enum {
    SLOTS = 11,
    SWEEP_WINDOWS = 2 * SLOTS + 1,
    LEAD = 48,
    /* A flank measures the background once its readings span this long. */
    FLANK_MIN = 160,
    /* Or once they hold this many trips: 2 * FLANK_MIN at a 50-cycle trip. */
    FLANK_TRIPS = 6,
    /* The onset grid's step: the light's centroid places the lattice within it. */
    ONSET_STEP = 96,
    /* A lit slot holds more than this share of a pulse, in 64ths (0.42). */
    LIT_SHARE_64 = 27,
    /* A slot after a lit one of a saturating byte is that pulse's tail if
     * its shortest reading lasts this many times the pulse's. */
    TAIL_READING = 8,
    /* Under sparse sampling, a slot after a lit one is that pulse's tail if
     * its brightest light over the background is under the pulse's over
     * this. */
    TAIL_EXCESS = 4,
    SEEK_PASSES = 4
};

enum { WINDOW_COUNT = 2 };
static const int16_t WINDOWS[WINDOW_COUNT] = {760, 1100};

/* A lattice that holds no byte scores below every one that does. */
#define SCORE_NONE INT64_MIN
#define SCORE_REJECT ((int64_t)1 << 40)
#define SCORE_VALID (-((int64_t)1 << 39))
#define SCORE_AMBIGUOUS ((int64_t)3 << 38)

typedef struct {
    int32_t q[SWEEP_WINDOWS], d[SWEEP_WINDOWS];
    /* Each pulse window's charge and time, weighted by where in the window
     * they fell: the light's centroid is the first less the background's
     * share of the second. */
    int32_t tq[SLOTS], td[SLOTS];
    /* Each pulse window's brightest reading of those whose charge goes to
     * it alone, as its charge and length: the most light it saw. Length zero
     * if none. */
    int32_t bq[SLOTS], bd[SLOTS];
    /* Each pulse window's largest excess charge in one reading wholly inside
     * it, over the scan's background: the light of the trips that reading
     * spent in the pulse, however many it merged; and that reading's length. */
    int32_t xq[SLOTS], xd[SLOTS];
    /* That reading's poll uncertainty (u: half its poll's step of charge),
     * and its trips (0 if pulled). */
    int32_t xu[SLOTS];
    uint8_t xn[SLOTS];
    /* Each flank's readings' lengths weighted by their middles, from the
     * sweep's origin: their centroid in time is this over the flank's d. */
    int32_t tf[SLOTS + 1];
    /* Each flank's floating trips and pulled readings: a poll moves a trip's
     * crossing against the background, a pulled reading's against the
     * pull-down. */
    uint8_t trips[SLOTS + 1], pulled[SLOTS + 1];
} Sweep;

static inline void count_flank(Sweep *s, int f, int32_t q)
{
    if (q >= IR_Q_SCALE) s->trips[f] += (uint8_t)(q / IR_Q_SCALE);
    else s->pulled[f]++;
}

/* The background over a byte: rate (charge x 256 a cycle) at cycle at of the
 * sweep, moving slope / 65536 a cycle. */
typedef struct {
    int32_t rate;
    int32_t slope;
    int32_t at;
} Background;

typedef struct {
    uint32_t t0;
    int32_t period;
    int32_t window;
    int64_t score;
    /* Moved by its light's centroids after it was judged: the judgement's
     * light no longer measures from this lattice. */
    bool nudged;
} Lattice;

typedef struct {
    int32_t e[SLOTS];      /* each slot's pulse window charge over its background */
    int32_t light[SLOTS];  /* lit slots: the light's centroid past the window opening, cycles */
    int32_t a;             /* one pulse's charge */
    int32_t line;          /* lit above it */
    int32_t xline;         /* by_reading: lit if the best reading's excess is above it */
    bool by_reading;       /* sparse and unsaturated: slots judged by their best reading */
    int32_t flank_rate;    /* the byte's background at its end, from its dark flanks; < 0 if unmeasured */
    int32_t flank_slope;   /* and its slope, Background's unit */
    uint32_t lit;          /* bit k + 1 for slot k */
    uint32_t settled;      /* verdict 6: lit, with each data slot in doubt settled by its best reading */
    uint32_t near;         /* verdict 6: the slots in doubt */
    bool decisive;         /* verdict 6: each settled slot's best reading a quarter of the gap clear of the middle */
    int verdict;           /* 1 byte; 2 no start; 3 slot -1 lit; 4 stop lit;
                              5 light in a flank; 6 a slot neither lit nor dark;
                              7 a slot darker than the background;
                              8 a lone start while another emitter is on the line */
} Judgement;

/* The first reading of the sweep: the earliest held that crosses after t. */
static uint32_t first_after(InfraredDecoder *decoder, uint32_t from, uint32_t t)
{
    uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    uint32_t i = from;
    if (i > decoder->pushed) i = decoder->pushed;
    if (i < oldest) i = oldest;
    while (i > oldest && (int32_t)(slot(decoder, i - 1u)->crossing - t) > 0) i--;
    while (i < decoder->pushed && (int32_t)(slot(decoder, i)->crossing - t) <= 0) i++;
    return i;
}

/* Keep (q, d) as the brightest reading if it outshines (*bq, *bd). */
static inline void brighter(int32_t *bq, int32_t *bd, int32_t q, int32_t d)
{
    if (d > 0 && (*bd == 0 || (int64_t)q * *bd > (int64_t)*bq * d)) {
        *bq = q;
        *bd = d;
    }
}

/* Every reading's charge goes to one window: the pulse window it touches (in
 * proportion, in the rare case it touches two), else the flank that holds it
 * whole. Readings that run past the sweep's ends are left out. */
PRICED static void sweep(InfraredDecoder *decoder, const Lattice *l, Sweep *s, uint32_t hint, bool timed)
{
    int32_t T = l->period, W = l->window;
    uint32_t origin = l->t0 - (uint32_t)(2 * T - W + LEAD);
    int32_t edge[SWEEP_WINDOWS + 1];
    edge[0] = 0;
    for (int j = 0; j < SLOTS; ++j) {
        edge[1 + 2 * j] = (j + 1) * T - W;
        edge[2 + 2 * j] = (j + 1) * T;
    }
    edge[SWEEP_WINDOWS] = (SLOTS + 1) * T - W;
    const int32_t end = edge[SWEEP_WINDOWS];
    const int32_t sbg = decoder->r_bg;
    memset(s, 0, sizeof(*s));
    uint32_t i = first_after(decoder, hint, origin);
    const uint32_t pushed = decoder->pushed;
    int w = 0;
    int32_t lo_e = 0, hi_e = edge[1];
    unsigned visits = 0;
    for (; i < pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        const int32_t rs = (int32_t)(r->release - origin), re = (int32_t)(r->crossing - origin);
        if (rs >= end) break;
        visits++;
        while (rs >= hi_e && w < SWEEP_WINDOWS - 1) {
            w++;
            lo_e = hi_e;
            hi_e = edge[w + 1];
        }
        const int32_t q = r->q;
        if (__builtin_expect(re <= hi_e, 1)) {
            /* Wholly inside one window. */
            if (w & 1) {
                int32_t at = ((rs + re) >> 1) - lo_e;
                brighter(&s->bq[w >> 1], &s->bd[w >> 1], q, re - rs);
                const int32_t x = q - ir_mul_shr8(sbg, re - rs);
                if (x > s->xq[w >> 1]) {
                    s->xq[w >> 1] = x;
                    s->xd[w >> 1] = re - rs;
                    s->xu[w >> 1] = r->u;
                    s->xn[w >> 1] = (uint8_t)(q / IR_Q_SCALE);
                }
                s->q[w] += q;
                s->d[w] += re - rs;
                s->tq[w >> 1] += q * at;
                s->td[w >> 1] += (re - rs) * at;
            } else if (rs >= 0) {
                s->q[w] += q;
                s->d[w] += re - rs;
                if (timed) {
                    s->tf[w >> 1] += (re - rs) * ((rs + re) >> 1);
                    count_flank(s, w >> 1, q);
                }
            }
            continue;
        }
        int last = w;
        while (last < SWEEP_WINDOWS - 1 && edge[last + 1] < re) last++;
        int p0 = (w & 1) ? w : w + 1;
        int p1 = (last & 1) ? last : last - 1;
        if (p0 <= p1) {
            if (p0 == p1) {
                int32_t at = ((rs + re) >> 1) - edge[p0];
                /* All its charge goes to that window: so does its excess,
                 * and its brightness. A saturated pulse's merged trips can
                 * begin a few cycles before the window opens (30 mA in
                 * bright light: three trips in 89 cycles, 8 before it), and
                 * left out, the slot's brightest reading was its tail's,
                 * an eighth of the pulse before's, and it read as that
                 * pulse's tail. Time from the flank only dims it. */
                brighter(&s->bq[p0 >> 1], &s->bd[p0 >> 1], q, re - rs);
                const int32_t x = q - ir_mul_shr8(sbg, re - rs);
                if (x > s->xq[p0 >> 1]) {
                    s->xq[p0 >> 1] = x;
                    s->xd[p0 >> 1] = re - rs;
                    s->xu[p0 >> 1] = r->u;
                    s->xn[p0 >> 1] = (uint8_t)(q / IR_Q_SCALE);
                }
                s->q[p0] += q;
                s->d[p0] += re - rs;
                s->tq[p0 >> 1] += q * at;
                s->td[p0 >> 1] += (re - rs) * at;
            } else {
                /* Touches two pulse windows: split at the flank between. */
                for (int p = p0; p <= p1; p += 2) {
                    int32_t a = p > p0 ? edge[p - 1] : rs;
                    int32_t b = p < p1 ? edge[p + 2] : re;
                    if (a < rs) a = rs;
                    if (b > re) b = re;
                    if (b <= a) continue;
                    int32_t part = q * (b - a) / (re - rs);
                    int32_t at = ((a + b) >> 1) - edge[p];
                    s->q[p] += part;
                    s->d[p] += b - a;
                    s->tq[p >> 1] += part * at;
                    s->td[p >> 1] += (b - a) * at;
                }
            }
        } else if (rs >= 0 && re <= end) {
            s->q[w] += q;
            s->d[w] += re - rs;
            if (timed) {
                s->tf[w >> 1] += (re - rs) * ((rs + re) >> 1);
                count_flank(s, w >> 1, q);
            }
        }
    }
    COST(COST_FITS, 1);
    COST(COST_VISITS, visits);
    (void)visits;
}

/* The background over a byte: at first the rate the scan followed up to the
 * start, then, once the lit slots are known, that of the flanks with a dark
 * slot either side. Those hold no pulse's edge jitter and no diode's tail.
 * Pooled, they measure even when a wide window leaves each flank shorter
 * than a reading. A pulse that saturates the pad (two trip charges or more)
 * leaves a tail that outlasts a slot in a dark room (0.08 of 10 mA takes 2000
 * cycles to fall to 1 uA), so for those bytes the dimmest dark flank is the
 * background: a tail only adds light, and the dimmest flank's noise is
 * nothing beside such pulses.
 * Light between pulses moves with a filament's flicker or a shadow. A dimmed
 * lamp that flickers fully at 120 Hz moves 2 pi 120 x 95 us = 7% of its
 * light over a byte at its steepest, a few uA under a 20 uA lamp: a dark slot
 * at either end of the byte is then off by a third of a 4 uA pulse. So the
 * background is a line: the early and late halves' dark flanks give a slope
 * where they differ by more than the noise lets them, and none otherwise:
 * twice the poll's (half a poll of background a floating trip, of the
 * pull-down a pulled reading, and a step holds across a flank's readings) and
 * each reading's own, the scan's floor's half (its 99.9th percentile) over the
 * root of the readings. Daylight's trips last 48 cycles, so a poll there is 2% a trip,
 * and its light moves under half a percent a byte: its background stays flat.
 * False if no such flank holds readings enough. */
typedef struct {
    int32_t q, d, t, trips, pulled;
} FlankPool;

static bool flank_pool(const Sweep *s, uint32_t dark, int f0, int f1, FlankPool *p)
{
    *p = (FlankPool){0, 0, 0, 0, 0};
    for (int f = f0; f <= f1; ++f) {
        if (!((dark >> f) & 1u)) continue;
        p->q += s->q[2 * f];
        p->d += s->d[2 * f];
        p->t += s->tf[f];
        p->trips += s->trips[f];
        p->pulled += s->pulled[f];
    }
    /* Each trip's crossing is placed within a poll: a rate's error falls with
     * the trips counted, not the cycles. Merged readings hold their trips in
     * less released time, so either measure qualifies. */
    return p->d >= 2 * FLANK_MIN || (p->d > 0 && p->q >= FLANK_TRIPS * IR_Q_SCALE);
}

static inline int32_t isqrt_small(int32_t n)
{
    int32_t r = 0;
    while ((r + 1) * (r + 1) <= n) r++;
    return r;
}

/* What a half's charge may be off by: twice its readings' half polls, and
 * one reading's noise over the root of its readings. A floating trip's poll
 * moves it by the background a cycle, a pulled reading's by r_pd a cycle, and
 * these add as the root of their count: sums of 16 readings spread 1075 on a
 * dark slow pad and 1679 floating at 40 uA, against 1214 and 1481
 * independent, 4856 and 5923 locked. (Under sparse sampling the readings'
 * period locks to the poll's; those bytes take no slope.) */
static int64_t half_error(const FlankPool *p, int32_t rate, int32_t r_pd, int32_t reading_noise)
{
    const int64_t poll =
        ((int64_t)rate * isqrt_small(p->trips) + (int64_t)r_pd * isqrt_small(p->pulled)) * (POLL_CYCLES / 2);
    return 2 * (poll >> 8) + (int64_t)reading_noise * isqrt_small(p->trips + p->pulled);
}

/* The scan's trend (per quiet reading, 1/16 of r_bg's unit) as a
 * background slope (r_bg's unit a cycle, x 65536). */
static inline int32_t trend_slope(int32_t r_trend, uint32_t quiet_d)
{
    return quiet_d ? (int32_t)(((int64_t)r_trend << 12) / (int32_t)quiet_d) : 0;
}

static bool dark_flank_line(const Sweep *s, uint32_t lit, bool saturated, bool sparse, int32_t r_pd,
                            int32_t reading_noise, int32_t r_trend, uint32_t quiet_d, bool lean, int32_t scan_rate,
                            int32_t scan_at, Background *bg)
{
    uint32_t dark = ~(lit | (lit << 1));
    bg->slope = 0;
    bg->at = 0;
    if (saturated) {
        int32_t least = -1;
        for (int f = 0; f <= SLOTS; ++f) {
            if (!((dark >> f) & 1u) || s->d[2 * f] < FLANK_MIN) continue;
            int32_t r = (int32_t)(((int64_t)s->q[2 * f] << 8) / s->d[2 * f]);
            if (least < 0 || r < least) least = r;
        }
        bg->rate = least;
        return least >= 0;
    }
    FlankPool all, e, l;
    if (!flank_pool(s, dark, 0, SLOTS, &all)) {
        /* No dark flank holds enough: the flat line lit nearly every slot.
         * The scan's background at the start (scan_rate, at scan_at), on its
         * trend: a 9.3 uA packet's first byte, rising with a ramp and a
         * 100 Hz swing, lit all but slot 2 and read as noise. */
        if (sparse || !r_trend) return false;
        bg->rate = scan_rate;
        bg->at = scan_at;
        bg->slope = trend_slope(r_trend, quiet_d);
        return true;
    }
    bg->rate = (int32_t)(((int64_t)all.q << 8) / all.d);
    bg->at = all.t / all.d;
    /* Under sparse sampling slots are judged by their best reading against
     * the scan's background (or, saturated, by the dimmest flank): a slope
     * would move no lit slot, and daylight moves under half a percent a byte. */
    /* The scan's trend followed the light up to the start. A byte's own
     * flanks cannot always measure it:
     * where the flat line lit nearly every slot (a 100 Hz swing and a ramp
     * moved a 9.3 uA packet's first byte 1.5 uA, ~5000 in a 1100-cycle
     * window, and it was read as noise), too few flanks are dark to split
     * in halves; and inside a packet the staircase's readings, which move
     * together, sum to less than the halves' error allows (a 5.4 uA byte's
     * swing at 0.85 of it, its stop read lit). Where no halves can be had
     * the trend is the slope. Inside a packet the halves' own slope stands
     * where they lean the trend's way by half their error at least; not the
     * trend's, which a peer's approach lifts with its pulses under the
     * floor (a 4.5 uA byte's stop read lit). Not for a first byte that has
     * halves: over a slow change from 1.5 to 160 uA the trend let a lone
     * noise start stand. */
    const bool halves = !sparse && flank_pool(s, dark, 0, SLOTS / 2, &e) && flank_pool(s, dark, SLOTS / 2 + 1, SLOTS, &l);
    if (!sparse && !halves) bg->slope = trend_slope(r_trend, quiet_d);
    if (halves) {
        /* The halves' rates differ by more than their errors, multiplied
         * through by both lengths: no division unless they do. */
        const int64_t diff = (int64_t)l.q * e.d - (int64_t)e.q * l.d;
        const int64_t err = half_error(&e, bg->rate, r_pd, reading_noise) * l.d +
                            half_error(&l, bg->rate, r_pd, reading_noise) * e.d;
        const int32_t ce = e.t / e.d, cl = l.t / l.d;
        const int64_t size = diff > 0 ? diff : -diff;
        if (cl > ce && (size > err || (lean && 2 * size > err && (diff > 0 ? r_trend > 0 : r_trend < 0)))) {
            const int32_t re = (int32_t)(((int64_t)e.q << 8) / e.d), rl = (int32_t)(((int64_t)l.q << 8) / l.d);
            bg->slope = (int32_t)(((int64_t)(rl - re) << 16) / (cl - ce));
        }
    }
    return true;
}

static inline int32_t background_at(const Background *bg, int32_t t)
{
    return bg->rate + (int32_t)(((int64_t)bg->slope * (t - bg->at)) >> 16);
}

/* The background's charge over readings d cycles long whose lengths weighted
 * by their middles (from the sweep's origin) sum to dt. */
static inline int32_t background_over(const Background *bg, int32_t d, int32_t dt)
{
    if (!bg->slope) return ir_mul_shr8(bg->rate, d);
    int64_t c = (int64_t)bg->rate * d + (((int64_t)bg->slope * ((int64_t)dt - (int64_t)bg->at * d)) >> 16);
    return (int32_t)(c >> 8);
}

static void excess_of(const Sweep *s, const Background *bg, const Lattice *l, Judgement *j, int32_t *flank_excess)
{
    const int32_t T = l->period, W = l->window;
    for (int k = 0; k <= SLOTS; ++k) flank_excess[k] = s->q[2 * k] - background_over(bg, s->d[2 * k], s->tf[k]);
    for (int k = 0; k < SLOTS; ++k) {
        const int32_t open = (k + 1) * T - W;
        j->e[k] = s->q[1 + 2 * k] - background_over(bg, s->d[1 + 2 * k], s->td[k] + open * s->d[1 + 2 * k]);
    }
}

static inline int32_t share_of(int32_t a)
{
    return (int32_t)(((int64_t)a * LIT_SHARE_64) >> 6);
}

/* Which slots hold well over a share of a pulse's charge, the lit slots' mean
 * (the start's to begin with). Lit slots hold less than the mean, not more: a
 * pulse split by the sampler's dead time loses its share of it, and a
 * saturating pulse that one reading swallows gives one trip charge where two
 * readings give two. In bright light the sampler sees a pulse only through
 * the readings that land in it (51 of every 224 cycles at 160 uA): a 390
 * cycle pulse shows one reading or two, so a lit slot may hold two thirds of
 * the mean. There (sparse: quiet readings under half the sampler's minimum
 * period) the last pass draws the line at a share of the dimmest lit slot,
 * never under a quarter of the mean: a diode's tail lights a dark window with
 * at most a sixth of a pulse. Not where readings tile the line, which sees
 * every pulse whole but for the dead time, and not for a pulse that saturates
 * the pad (two trip charges or more): the sampler counts its tail's trips, as
 * many as half the pulse's, and its readings come every poll.
 *
 * Saturation also caps a pulse's charge at a trip per poll while a tail's
 * light counts in full, so a long tail (a 940 nm emitter's light reaches deep
 * into the diode, and its carriers take thousands of cycles to diffuse out)
 * can put four tenths of a saturated pulse's charge into the slot after. What
 * tells them apart is brightness: a slot later the tail carries a twentieth
 * of its pulse's light at most, so its shortest reading lasts twenty times the
 * pulse's. A pulse the sampler catches late shows a shortest reading a few
 * times its neighbour's, so a slot after a lit one is its tail above eight.
 *
 * Under sparse sampling the tail meets the lowered line instead: the readings
 * that land in a pulse are few, while a tail's light, though faint, lies in
 * every reading of the slot after, and the poll rounds it up to a step of
 * the background. There every pulse holds a reading wholly inside it (the
 * shortest pulse outlasts the sampler's period and a reading), so a slot's
 * shortest reading shows its pulse's light in full. A slot after a lit one is
 * a tail if that light, over the background, is under a quarter of the lit
 * slot's: the tail is a twentieth, a poll step adds a few hundredths of the
 * background, and at the floor a pulse adds a fifth. */
/* Whether a window whose brightest reading (q over d) is only the tail of
 * light whose brightest is (lq over ld): under saturation or sparse sampling
 * only. Rates compare multiplied through by both lengths, without a division:
 * a tail is under 1 / TAIL_READING of the light when saturated, and under
 * sparse sampling its excess over the background bg (charge x 256 per cycle)
 * is under 1 / TAIL_EXCESS of the light's. */
static inline bool fainter(int32_t q, int32_t d, int32_t lq, int32_t ld, bool saturated, bool sparse, int32_t bg)
{
    if (d <= 0 || ld <= 0) return false;
    if (saturated) return (int64_t)TAIL_READING * q * ld < (int64_t)lq * d;
    if (!sparse) return false;
    return 256 * ((int64_t)TAIL_EXCESS * q * ld - (int64_t)lq * d) < (int64_t)(TAIL_EXCESS - 1) * bg * d * ld;
}

/* Whether slot k's light is only the tail of slot k-1's, under sparse
 * sampling: light after a pulse that only falls. Each reading's excess charge
 * is the light of the trips it spent in a pulse, whatever else it merged, so
 * it does not dilute as a rate would. Trips start at most about 190 cycles
 * apart, so the shortest pulse (390 cycles) holds a whole trip, and a window
 * of 320 cycles merges at most three: a pulse's best reading is at least a
 * third of the one before. A tail a slot later is a twentieth of its pulse at
 * most, and below the poll's resolution it shows only as a crossing moved a
 * poll earlier, a step of the background in a reading. A slot is a tail if its
 * best reading holds under a quarter of the one before. */
static inline bool decays_into(const Sweep *s, int k)
{
    /* Per trip: a reading's excess is the light of the trips it spent in a
     * pulse, and the batch's last reading is a single trip followed by the
     * minimum period's blind wait. A 48 uA bit at 140 uA met one 21-cycle
     * trip, 13,678, after a three-trip reading of 58,318, and read as its
     * tail: 13,678 a trip against 19,439. */
    const int32_t n = s->xn[k] ? s->xn[k] : 1, m = s->xn[k - 1] ? s->xn[k - 1] : 1;
    return (int64_t)TAIL_EXCESS * s->xq[k] * m < (int64_t)s->xq[k - 1] * n;
}

/* Under sparse sampling a slot's charge sums three or four readings, each
 * off by up to a poll of background per trip, and the steps hold for many
 * readings together (the poll grid moves against the trips only as the light
 * or core 0's load moves): a window's error is a poll a trip, ~1.4k a trip at
 * 160 uA, against ~10k a trip a 30 uA pulse adds. Every pulse holds a reading
 * wholly inside it (classify()), and that reading shows its light against
 * one reading's error alone. So there a slot is lit by its best reading's
 * excess (Sweep.xq) and the line is drawn as for charges: a quarter of the
 * start's to begin with (the best reading of a pulse holds one to three of
 * its trips), then from the dimmest lit slot. The noise of one reading's
 * excess is what the scan's own floor learns, and never less than the poll
 * allows: a crossing placed mid-poll is off by half a poll of background, and
 * a floor clears that extreme by a factor of two (floor_of()). Light that
 * holds steady between packets can leave every quiet reading on the same
 * side of its poll, so the scan sees none of it, while a packet's pulses and
 * core 0's work move the trips against the polls. */
static void classify_by_reading(Judgement *j, const Sweep *s, int32_t xfloor)
{
    int32_t xa = s->xq[1];
    int32_t xline = xa / 4;
    if (xline < xfloor) xline = xfloor;
    uint32_t weighed = 0, tails = 0;
    j->lit = 0;
    for (int pass = 0; pass < 3 && xa > 0; ++pass) {
        int32_t xsum = 0, xleast = INT32_MAX, sum = 0, least = INT32_MAX;
        int n = 0;
        uint32_t lit = 0;
        bool after_lit = false;
        for (int k = 1; k < SLOTS - 1; ++k) {
            bool lit_here = s->xq[k] > xline;
            if (lit_here && after_lit) {
                if (!((weighed >> k) & 1u)) {
                    weighed |= 1u << k;
                    if (decays_into(s, k)) tails |= 1u << k;
                }
                lit_here = !((tails >> k) & 1u);
            }
            after_lit = lit_here;
            if (lit_here) {
                lit |= 1u << k;
                xsum += s->xq[k];
                if (s->xq[k] < xleast) xleast = s->xq[k];
                sum += j->e[k];
                if (j->e[k] < least) least = j->e[k];
                n++;
            }
        }
        j->lit = lit;
        if (!n) break;
        xa = xsum / n;
        xline = share_of(xleast);
        if (xline < xa / 4) xline = xa / 4;
        if (xline < xfloor) xline = xfloor;
        j->a = sum / n;
        j->line = share_of(least);
        if (j->line < j->a / 4) j->line = j->a / 4;
    }
    j->xline = xline;
}

static void classify(Judgement *j, bool sparse, const Sweep *s, int32_t xfloor)
{
    int32_t a = j->e[1];
    j->by_reading = sparse && a < 2 * IR_Q_SCALE;
    j->xline = 0;
    if (j->by_reading) {
        j->a = a;
        j->line = a / 4;
        classify_by_reading(j, s, xfloor);
        return;
    }
    int32_t line = share_of(a);
    /* The start's light says whether the pulses saturate: a mean that the
     * partly seen ones pull under two trips does not unsaturate them. */
    const bool saturated = a >= 2 * IR_Q_SCALE;
    j->lit = 0;
    for (int pass = 0; pass < 3 && a > 0; ++pass) {
        int32_t sum = 0;
        int n = 0;
        uint32_t lit = 0;
        bool after_lit = false;
        for (int k = 1; k < SLOTS - 1; ++k) {
            bool lit_here = j->e[k] > line;
            /* Saturated light is clipped by the polls, and a pulse is seen
             * only as far as the sampler is not blind: on a fast pad the
             * sampler saw one pulse in a 15-cycle reading and a 63-cycle one
             * between gaps of 193 and 275 cycles, 0.32 of the lit mean. Its
             * brightest reading is the pulse's brightness: a slot that holds
             * a quarter of the mean or more is lit if that reading is no
             * fainter than a quarter of the start's (a tail is under an
             * eighth, below). */
            if (!lit_here && saturated && 4 * j->e[k] > a && s->bd[k] > 0 && s->bd[1] > 0 &&
                4 * (int64_t)s->bq[k] * s->bd[1] >= (int64_t)s->bq[1] * s->bd[k])
                lit_here = true;
            /* A tail is fainter by its brightest reading (TAIL_READING),
             * holds less light in its best one, and fewer trips. A 30 mA
             * tail's best reading holds a trip or two against its pulse's
             * three: 0.49-0.66 of its excess, 12.2-38 times fainter by
             * length. A pulse the sampler caught late or in part merged as
             * many trips as the one before over a longer span, the dark
             * before its first trip or between its trips in it: three in
             * 441 cycles against the start's three in 53 (8.3 times
             * fainter, the same excess); a 480-cycle pulse's three over
             * 491 (27 times fainter, 0.65 by excess, the background taken
             * over the dark between its trips). And a tail is its pulse's
             * own carriers decaying, so its window holds less charge than
             * the pulse's: a pulse whose edge jitter (128 cycles) left its
             * best reading short and partial held 311,891 after one of
             * 300,628 and was read as its tail (joint #1878, fresh draws). */
            if (lit_here && after_lit && saturated)
                lit_here = !(j->e[k] < j->e[k - 1] &&
                             4 * (int64_t)s->xq[k] < 3 * (int64_t)s->xq[k - 1] && s->xn[k] < s->xn[k - 1] &&
                             fainter(s->bq[k], s->bd[k], s->bq[k - 1], s->bd[k - 1], true, false, 0));
            after_lit = lit_here;
            if (after_lit) {
                lit |= 1u << k;
                sum += j->e[k];
                n++;
            }
        }
        j->lit = lit;
        if (!n) break;
        a = sum / n;
        line = share_of(a);
    }
    j->a = a;
    j->line = line;
}

/* The brightest reading that lies wholly in flank f of the lattice, as
 * sweep() counts them, into (*bq, *bd); length zero if none. Only a flank that
 * holds light asks. Whether the light rose to it, a reading before it in the
 * flank fainter than it as a tail is than its pulse, into *rose. */
static void flank_brightest(InfraredDecoder *decoder, const Lattice *l, int f, uint32_t hint,
                            int32_t *bq, int32_t *bd, bool *rose)
{
    int32_t mq = 0, md = 0;
    *rose = false;
    const int32_t T = l->period, W = l->window;
    const uint32_t origin = l->t0 - (uint32_t)(2 * T - W + LEAD);
    const int32_t lo = f * T, hi = (f + 1) * T - W;
    *bq = 0;
    *bd = 0;
    for (uint32_t i = first_after(decoder, hint, origin + (uint32_t)lo); i < decoder->pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        const int32_t rs = (int32_t)(r->release - origin), re = (int32_t)(r->crossing - origin);
        if (rs >= hi) break;
        if (rs < lo || re > hi) continue;
        if (md == 0 || (int64_t)r->q * md < (int64_t)mq * (re - rs)) {
            mq = r->q;
            md = re - rs;
        }
        if (fainter(mq, md, r->q, re - rs, true, false, 0)) *rose = true;
        brighter(bq, bd, r->q, re - rs);
    }
}

/* What a start window's charge may be off by from its polls alone. A
 * floating trip crosses somewhere in its last poll, and the background sits
 * on the polls of the readings that set it: under steady light neither
 * dithers, so where a window's readings poll at another phase than those, its
 * error does not cancel over its trips but adds, up to a poll of background a
 * trip. Lone trips all take one path through the sampler, and move with the
 * background as the light moves them across their polls; a merged trip takes
 * another, and polls at another phase: on a fast pad (10 pF at a 2.475 V
 * trip, 20 uA) it measures 108 cycles where a lone one measures 110, and a
 * start window of three merged readings shows 7300 over the lone ones'
 * background, a poll a trip. A start must stand above its merged trips'
 * polls. (Judged by reading, each reading clears its own:
 * classify_by_reading().) */
static int32_t start_quantization(InfraredDecoder *decoder, const Lattice *l, uint32_t hint)
{
    const uint32_t open = l->t0 - (uint32_t)LEAD;
    const uint32_t pushed = decoder->pushed;
    int32_t polls = 0;
    for (uint32_t i = first_after(decoder, hint, open); i < pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        if ((int32_t)(r->release - open) >= l->window) break;
        if (r->q >= 2 * IR_Q_SCALE) polls += r->gap;
    }
    return ir_mul_shr8(decoder->r_bg, polls);
}

/* What the start window's readings may show from their polls alone, each up
 * to its poll's step. And where the quiet readings before were pulled and a
 * reading in the window crossed floating, the background the pulled ones
 * taught is itself off by up to their poll's range (quiet_hw): light that
 * sits at the pull-down's switch crosses just before it or is pulled just
 * after, and a lamp's swing moved a run of readings from pulled (60,740 in
 * 457 cycles) to floating (65,536 in 450), 5,700 apart, which laid a first
 * byte in doubt with no signal at all. */
static int32_t start_steps(InfraredDecoder *decoder, const Lattice *l, uint32_t hint)
{
    const uint32_t open = l->t0 - (uint32_t)LEAD;
    const uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    const uint32_t first = first_after(decoder, hint, open);
    const bool pulled_before = decoder->path_ref == 0u || (first > oldest && slot(decoder, first - 1u)->q < IR_Q_SCALE);
    int32_t steps = 0;
    for (uint32_t i = first; i < decoder->pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        if ((int32_t)(r->release - open) >= l->window) break;
        steps += poll_step(decoder, r);
        if (pulled_before && r->q >= IR_Q_SCALE)
            steps += ir_mul_shr8(2 * decoder->quiet_hw, (int32_t)(r->crossing - r->release));
    }
    return steps;
}

/* Whether a reading in window k holds more light than its poll alone can
 * show: a step of the staircase moves a reading by one poll, a pulse by as
 * much as its light (a 4 uA pulse at 60 uA: 3,831 in a reading against a
 * step of 2,391). Where the quiet readings are pulled (the path the
 * background follows), a floating one may only have crossed just before the
 * switch, by the pulled readings' range (window_steps()): a quiet line
 * crossing 4 cycles past the switch put 3,846 in a floating reading at 450
 * cycles among pulled ones at 457. */
static bool beyond_steps(InfraredDecoder *decoder, const Lattice *l, uint32_t hint, int k)
{
    const uint32_t open = l->t0 - (uint32_t)LEAD + (uint32_t)((k - 1) * l->period);
    const uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    const uint32_t first = first_after(decoder, hint, open);
    const bool pulled_before = decoder->path_ref == 0u || (first > oldest && slot(decoder, first - 1u)->q < IR_Q_SCALE);
    for (uint32_t i = first; i < decoder->pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        if ((int32_t)(r->release - open) >= l->window) break;
        const int32_t d = (int32_t)(r->crossing - r->release);
        const int32_t x = i < decoder->scanned ? r->x : r->q - r->u - background_charge(decoder->r_bg, d, r->gap);
        int32_t step = poll_step(decoder, r);
        if (pulled_before && r->q >= IR_Q_SCALE) step += ir_mul_shr8(2 * decoder->quiet_hw, d);
        if (x > step) return true;
    }
    return false;
}

/* Lay the lattice and say what it holds. */
/* A slot in doubt, by the reading that saw most of it. A slot's charge sums
 * two or three readings, and a reading the pull-down ends is quantized by its
 * poll: readings of one length take one of two charges a poll of the
 * pull-down apart (r_pd x 4 cycles, ~2000 at 20 uA), and as the light moves
 * they step from one to the other, so the background they show is a
 * staircase that holds for many readings. A dark window of two high readings
 * against a line through few reaches the line that a pulse split by the
 * sampler's dead time pulls down, or crosses it (4 uA under a flickering
 * lamp: a dark slot summed 5000 over a line of 3700, its best reading 1700,
 * the dark slots' 300 to 1200, the lit slots' 6000 to 11000). A pulse puts a
 * third of itself or more into one reading, a dark slot's best reading only
 * a step. So a slot is in doubt if its charge is within the margin of the
 * line, or if it is lit by its charge while its best reading, over the
 * byte's own background, holds under a quarter of the lit slots' mean or
 * within its own poll's step (2u), as far as the poll alone moves a dark
 * reading: on a strongly pulled pad a step is a sixth of a pulse (C=19 R=25:
 * 3617), and three readings of the upper class in a window summed a dark
 * slot 860 over the line while its best reading held 0.254 of the lit mean.
 * Not a step and half a floor: a weak pulse split across two readings put
 * 2078 in each against a step of 1504. Each
 * goes to the side whose best reading it is nearer, between the dimmest
 * undoubted lit data slot's and the brightest undoubted dark one's. Slot -1
 * and the stop must be dark: one that settles lit frames the byte wrongly.
 * Returns the verdict: 1 if no slot is in doubt or only slot -1 and the stop
 * were and settled dark; 3 or 4 if one of those settled lit; 6 if a data slot
 * was in doubt (j->settled holds the slots settled), or if the doubt could
 * not settle (no undoubted slot of either side to measure from, or a slot in
 * doubt with no reading wholly inside it). Under saturation (a trip a poll)
 * only the margin (ambiguous: the slots near the line). Under sparse
 * sampling classify_by_reading() already judged by reading, so a data slot
 * whose best reading is in doubt settles by its window's charge, against a
 * share of the undoubted lit slots' mean: a lit window there holds one
 * reading of the pulse's two or more, half its charge at the least, while
 * at ~90 uA a dark slot's lone reading of noise sat 128 over the line by
 * reading and held 0.15 of the start's charge. That settles a byte inside a
 * packet only. */
/* Each pulse window's best two adjacent readings that touch it, by their
 * excess over the byte's background: a pulse no longer than a reading lies
 * wholly in two (a slow pad's readings, 565 cycles, outlast the longest
 * pulse), where one reading may hold only half of it, as near the line as a
 * dark reading's poll step; a dark window's two hold two steps at most. */
static void pair_excess(InfraredDecoder *decoder, const Lattice *l, uint32_t hint, const Background *line,
                        int32_t *px)
{
    const int32_t T = l->period, W = l->window;
    const uint32_t origin = l->t0 - (uint32_t)(2 * T - W + LEAD);
    for (int k = 0; k < SLOTS; ++k) px[k] = INT32_MIN;
    uint32_t i = first_after(decoder, hint, origin);
    /* The reading before: its window (-1 if in a flank), charge, length and
     * end, so a pulse across a window's edge counts in that window: a pulse
     * edge's jitter and the centroid's error (a reading's length on a slow
     * pad) put one 36 cycles from its window, 3,806 in the flank and 2,749
     * in the window, and neither read lit. Adjacent across the dead time
     * only: further, the dark between says two lights. */
    int prev_k = -2;
    int32_t prev_q = 0, prev_d = 0;
    uint32_t prev_end = 0;
    for (; i < decoder->pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        const int32_t rs = (int32_t)(r->release - origin), re = (int32_t)(r->crossing - origin);
        if (rs >= (SLOTS + 1) * T - W) break;
        /* The window it touches, if any: [(k+1)T - W, (k+1)T). A flank
         * outlasts a reading, so it touches one at most. */
        int k = -1;
        for (int c = (re + W) / T - 1; c >= rs / T - 1 && c >= 0; --c) {
            if (c < SLOTS && rs < (c + 1) * T && re > (c + 1) * T - W) {
                k = c;
                break;
            }
        }
        const int32_t d = re - rs;
        const bool adjacent = prev_k != -2 && (int32_t)(r->release - prev_end) <= SAMPLER_DEAD_MAX;
        if (d < LONGEST_PULSE) {
            prev_k = -2;
            continue;
        }
        /* The pair's window: this reading's, or the one before's when this
         * reading lies in the flank after it. */
        const int pk = k >= 0 ? k : (adjacent ? prev_k : -1);
        if (pk >= 0) {
            const int32_t local = background_at(line, (pk + 1) * T - W / 2);
            const int32_t x = r->q - ir_mul_shr8(local, d);
            if (k >= 0 && x > px[pk]) px[pk] = x;
            /* Across a flank only for a data slot: slot -1 and the stop are
             * the framing's dark reference, and the start's light coming
             * early into the flank after slot -1 (0xaa at 7.9 uA) put
             * a lit 0xaa's bit 1 under it. */
            const bool across = prev_k == -1 || k == -1;
            if (adjacent && (prev_k == pk || (across && pk >= 2 && pk < SLOTS - 1))) {
                const int32_t xp = prev_q - ir_mul_shr8(local, prev_d);
                const int32_t sum = (xp > 0 ? xp : 0) + (x > 0 ? x : 0);
                if (sum > px[pk]) px[pk] = sum;
            }
        }
        prev_k = k;
        prev_q = r->q;
        prev_d = d;
        prev_end = r->crossing;
    }
}

static int settle_by_reading(InfraredDecoder *decoder, uint32_t hint, Judgement *j, const Sweep *s, const Background *line, const Lattice *l, int32_t sbg,
                             int32_t margin, bool saturated, uint32_t ambiguous, int32_t class_hw)
{
    j->settled = j->lit;
    j->near = 0;
    j->decisive = false;
    if (saturated || j->by_reading) {
        j->near = ambiguous;
        if (!ambiguous) return 1;
        /* The start in doubt leaves the byte in doubt. Slot -1 or the stop
         * in doubt leaves the framing in doubt, not the data slots: they
         * settle all the same, or a packet takes them as they lie (daylight
         * 30 uA on 30 pF: the stop near its line by reading, and bit 6 at
         * 1,794 by a lit mean of 16,310 went in lit). */
        if (!j->by_reading || (ambiguous & 2u)) return 6;
        int32_t sum = 0, n = 0;
        for (int k = 1; k < SLOTS - 1; ++k) {
            if ((j->lit & ~ambiguous) & (1u << k)) {
                sum += j->e[k];
                n++;
            }
        }
        if (!n) return 6;
        const int32_t share = share_of(sum / n);
        for (int k = 2; k < SLOTS - 1; ++k) {
            if (!((ambiguous >> k) & 1u)) continue;
            if (j->e[k] > share) j->settled |= 1u << k;
            else j->settled &= ~(1u << k);
        }
        /* Never decisive: noise in bright light lays such lattices too
         * (a lone reading over the line in the slot after the start), and
         * a packet's first byte has no packet to measure it by. */
        return 6;
    }
    int32_t ex[SLOTS];
    int32_t lit_sum = 0, lit_n = 0;
    uint32_t near = 0, blind = 0;
    for (int k = 0; k < SLOTS; ++k) {
        const int32_t off = j->e[k] - j->line;
        if (off < margin && off > -margin) near |= 1u << k;
        if (s->xd[k] <= 0) {
            blind |= 1u << k;
            continue;
        }
        const int32_t local = background_at(line, (k + 1) * l->period - l->window / 2);
        ex[k] = s->xq[k] - ir_mul_shr8(local - sbg, s->xd[k]);
        if (k >= 1 && k < SLOTS - 1 && (j->lit & (1u << k))) {
            lit_sum += ex[k];
            lit_n++;
        }
    }
    /* And within the background's poll classes where they show (class_hw:
     * judge()). */
    for (int k = 2; k < SLOTS - 1; ++k) {
        if ((j->lit & (1u << k)) && !((blind >> k) & 1u) &&
            (4 * lit_n * (int64_t)ex[k] < lit_sum || ex[k] < 2 * s->xu[k] + ir_mul_shr8(2 * class_hw, s->xd[k])))
            near |= 1u << k;
    }
    /* On a slow pad a pulse lies in two adjacent readings, and one that
     * crosses a window's edge leaves the window under the line and its
     * flank under the bump: a dark data slot whose pair holds half the lit
     * slots' mean is in doubt too. */
    int32_t px[SLOTS];
    const bool slow = decoder->quiet_d >= LONGEST_PULSE;
    if (slow) {
        pair_excess(decoder, l, hint, line, px);
        for (int k = 2; k < SLOTS - 1; ++k)
            if (!(j->lit & (1u << k)) && lit_n && px[k] != INT32_MIN && 2 * lit_n * (int64_t)px[k] >= lit_sum)
                near |= 1u << k;
    }
    j->near = near;
    if (!near) return 1;
    if ((near & blind) || (near & 2u)) return 6;
    if (!slow) pair_excess(decoder, l, hint, line, px);
    /* Every slot by the same measure: a doubt measured by its pair against
     * lit slots measured by one reading put the line at 1,931, and a dark
     * slot's 1,031 in each of two readings read lit, against pulses whose
     * pairs held 5,915 and 6,179. */
    for (int k = 0; k < SLOTS; ++k)
        if (!((blind >> k) & 1u) && px[k] != INT32_MIN && px[k] > ex[k]) ex[k] = px[k];
    /* The slot before the start and the stop are dark by the framing: a
     * byte whose every data slot is lit has them alone (0xaa on the wire
     * under a 95% flicker, its stop in doubt at 659 with no dark slot to
     * measure it by, and the packet's first three bytes lost). */
    int32_t lit_ref = INT32_MAX, dark_ref = INT32_MIN;
    for (int k = 0; k < SLOTS; ++k) {
        if (((near | blind) >> k) & 1u) continue;
        if (k >= 1 && k < SLOTS - 1 && (j->lit & (1u << k))) {
            if (ex[k] < lit_ref) lit_ref = ex[k];
        } else if (!(j->lit & (1u << k)) && ex[k] > dark_ref) {
            dark_ref = ex[k];
        }
    }
    if (lit_ref == INT32_MAX || dark_ref == INT32_MIN || lit_ref <= dark_ref) return 6;
    const int32_t mid = dark_ref + ((lit_ref - dark_ref) >> 1);
    if ((near & 1u) && ex[0] > mid) return 3;
    if ((near >> (SLOTS - 1) & 1u) && ex[SLOTS - 1] > mid) return 4;
    int verdict = 1;
    const int32_t clear = (lit_ref - dark_ref) >> 2;
    j->decisive = true;
    for (int k = 2; k < SLOTS - 1; ++k) {
        if (!((near >> k) & 1u)) continue;
        verdict = 6;
        if (ex[k] > mid) j->settled |= 1u << k;
        else j->settled &= ~(1u << k);
        if (ex[k] - mid < clear && mid - ex[k] < clear) j->decisive = false;
    }
    return verdict;
}

PRICED static void judge(InfraredDecoder *decoder, const Lattice *l, uint32_t hint, Judgement *j)
{
    Sweep s;
    /* Sparse: a quiet reading covers under half the time between readings,
     * so a pulse can fall mostly in the blind time and show in one reading.
     * Measured against the sampler's minimum period, merged readings (127
     * cycles, 370 apart at 150 uA) were not, and a 35 uA pulse's slot summed
     * its one lit reading with two dark ones and read dark (joint #584). */
    uint32_t period = INFRARED_MIN_SAMPLE_CYCLES;
    if (decoder->trigger >= 2u) {
        /* The readings just before the start are the line's own. */
        const uint32_t apart = slot(decoder, decoder->trigger - 1u)->release - slot(decoder, decoder->trigger - 2u)->release;
        if (apart > period) period = apart;
    }
    const bool sparse = decoder->quiet_d != 0u && 2u * decoder->quiet_d < period;
    /* A sparse byte's background takes no slope (dark_flank_line()): its
     * flanks' times and counts go unused. */
    sweep(decoder, l, &s, hint, !sparse);
    Background line = {decoder->r_bg, 0, 0};
    int32_t flank_excess[SLOTS + 1];
    excess_of(&s, &line, l, j, flank_excess);
    int32_t xfloor = ir_mul_shr8(decoder->r_bg, POLL_CYCLES);
    if (xfloor < decoder->q_v_allow) xfloor = decoder->q_v_allow;
    classify(j, sparse, &s, xfloor);
    j->flank_rate = -1;
    j->flank_slope = 0;
    /* A sloped background can move the lit slots, and the flanks with them:
     * once more from those. */
    for (int round = 0; round < 2 && j->lit; ++round) {
        Background b;
        if (!dark_flank_line(&s, j->lit, j->a >= 2 * IR_Q_SCALE, sparse, decoder->r_pd, decoder->q_v_allow / 2, decoder->r_trend, decoder->quiet_d,
                             decoder->track_valid && (int32_t)(l->t0 - decoder->track_end) < PACKET_GAP, decoder->r_bg,
                             2 * l->period - l->window, &b))
            break;
        const uint32_t was = j->lit;
        line = b;
        /* The scan carries on from the flanks' line where the byte ends, and
         * its slope as the trend: a line takes a slope only where it is
         * significant over the byte (dark_flank_line()), which a ripple's
         * cycles inside a byte average away and a lamp's 120 Hz swing, a
         * hundred bytes long, holds. Handed on from the line's middle without
         * it, the scan's background lagged half a byte of the swing, 2000 a
         * reading at 20 uA, and the quiet line after a 4 uA byte read lit. */
        j->flank_rate = background_at(&line, (SLOTS + 1) * l->period - l->window);
        j->flank_slope = line.slope;
        excess_of(&s, &line, l, j, flank_excess);
        classify(j, sparse, &s, xfloor);
        if (j->lit == was || !line.slope) break;
    }
    const int32_t bg = line.rate;
    /* Where each lit slot's light sits past its window's opening. */
    for (int k = 0; k < SLOTS; ++k) {
        j->light[k] = 0;
        if (!(j->lit & (1u << k)) || j->e[k] <= 0) continue;
        const int32_t local = background_at(&line, (k + 1) * l->period - l->window / 2);
        int64_t m = (int64_t)s.tq[k] - (((int64_t)local * s.td[k]) >> 8);
        if (m > INT32_MAX) m = INT32_MAX;
        if (m < -INT32_MAX) m = -INT32_MAX;
        /* The centroid of light inside a window lies inside it. */
        int32_t c = (int32_t)m / j->e[k];
        j->light[k] = c < 0 ? 0 : (c > l->window ? l->window : c);
    }
    int32_t floor = decoder->slot_allow;
    int32_t a = j->a;
    /* Inside a packet a byte is measured by the packet's light: its lit slots
     * together, not one slot against the noise (8 uA at 32 uA: nine slots at
     * 9,450-10,631 under a floor of 10,334, the packet's bytes at ~11,000).
     * Three lit slots at least, each with half the packet's light: one or two
     * can be a start split across its window and the next, framed half a bit
     * off, and slots of noise a third of the packet's can sit beside a pulse.
     * The floor still says how near the line a slot is in doubt: a bit the
     * dead time took a third of (2,208 by a line of 2,700, a packet at
     * 6,401) is not read dark unasked. */
    bool packets = false;
    if (decoder->track_valid && (int32_t)(l->t0 - decoder->track_end) < PACKET_GAP && 2 * a >= floor &&
        __builtin_popcount(j->lit & 0x3feu) >= 3) {
        packets = true;
        for (int k = 1; k < SLOTS - 1; ++k)
            if ((j->lit & (1u << k)) && 2 * j->e[k] < decoder->byte_amplitude) packets = false;
    }
    if ((a < floor && !packets) || !(j->lit & 2u)) {
        j->verdict = 2;
        return;
    }
    /* A slot within half a floor of the line could be either: the noise
     * reaches that far. */
    int32_t half = j->line;
    int32_t margin = floor / 2;
    /* A pulse's tail can light the slot after it (classify()): the stop
     * after a lit last bit, or slot -1 after the last byte's, which is far
     * fainter than the start. */
    const bool saturated = a >= 2 * IR_Q_SCALE;
    /* By reading, slot -1 and the stop are lit past the line and their best
     * reading's own poll step: at 60 uA the quiet readings stepped 2,900 by
     * the poll, a weak 6.6 uA byte's dimmest lit reading set the line at
     * 2,670, and slot -1's step read lit and lost the packet's framing. */
    /* But a framing slot as bright as a lit data slot is lit: where the
     * sampler sees a pulse as one or two steps (45 uA at 160 uA, trip
     * 2.475 V), slot -1 at 23,417 stood under its step while data slots at
     * 22,353 read lit, and a lattice a slot late held the byte. */
    const int32_t step_bg = ir_mul_shr8(bg, LAST_POLL_MAX);
    int32_t dimmest = INT32_MAX;
    if (j->by_reading)
        for (int k = 1; k < SLOTS - 1; ++k)
            if ((j->lit & (1u << k)) && s.xq[k] < dimmest) dimmest = s.xq[k];
    int32_t first_step = 2 * s.xu[0] + step_bg, stop_step = 2 * s.xu[SLOTS - 1] + step_bg;
    if (first_step >= dimmest) first_step = dimmest - 1;
    if (stop_step >= dimmest) stop_step = dimmest - 1;
    const int32_t first_line = j->xline > first_step ? j->xline : first_step;
    const int32_t stop_line = j->xline > stop_step ? j->xline : stop_step;
    if (j->by_reading ? s.xq[0] > first_line
                      : j->e[0] > half && !fainter(s.bq[0], s.bd[0], s.bq[1], s.bd[1], saturated, sparse, bg)) {
        j->verdict = 3;
        return;
    }
    if (j->by_reading ? s.xq[SLOTS - 1] > stop_line && !((j->lit & (1u << (SLOTS - 2))) && decays_into(&s, SLOTS - 1))
                      : j->e[SLOTS - 1] > half &&
                            !((j->lit & (1u << (SLOTS - 2))) &&
                              fainter(s.bq[SLOTS - 1], s.bd[SLOTS - 1], s.bq[SLOTS - 2], s.bd[SLOTS - 2], saturated, sparse, bg))) {
        j->verdict = 4;
        return;
    }
    uint32_t ambiguous = 0;
    /* By reading, one reading's noise is the scan's floor. */
    const int32_t xmargin = decoder->q_v_allow / 2;
    for (int k = 0; k < SLOTS; ++k) {
        int32_t off = j->e[k] - half;
        if (j->by_reading) {
            off = s.xq[k] - j->xline;
            if (off < xmargin && off > -xmargin) ambiguous |= 1u << k;
        } else if (off < margin && off > -margin) {
            ambiguous |= 1u << k;
        }
        /* Light is never negative: a slot far darker than the background says
         * the background is wrong. Half a pulse of room: a strongly pulled
         * pad quantizes its readings in steps of a sixth of a pulse, and a
         * window of two low readings sits that far under. */
        if (j->e[k] < -(floor + a / 2)) {
            j->verdict = 7;
            return;
        }
    }
    /* Light in a flank beyond the background: a pulse where the byte has
     * none. A diode's tail lights the flank after a lit slot with at most
     * 0.17 x 300 cycles of the peak, a sixth of the shortest pulse, under the
     * half-pulse line. A pulse that trips the pad twice or more saturates it,
     * and the sampler then counts a trip charge for every poll the tail keeps
     * above it, as many as half the pulse's: the flank after a lit slot of
     * such a byte is the tail's. */
    /* Inside a packet a flank holding half the packet's pulse is a pulse,
     * whatever the floor: under a 47% 120 Hz flicker a slow pad's floor
     * reached 10,830 against pulses of 10,000-16,000, and a lattice half a
     * bit late held the start's whole reading, 9,965, in its first flank,
     * with the dark readings either side within 300 of the line. */
    int32_t flank_floor = floor;
    if (decoder->track_valid && (int32_t)(l->t0 - decoder->track_end) < PACKET_GAP &&
        decoder->byte_amplitude > 0 && decoder->byte_amplitude / 2 < flank_floor)
        flank_floor = decoder->byte_amplitude / 2;
    int32_t bump_max = share_of(a) > flank_floor ? share_of(a) : flank_floor;
    uint32_t after_lit = saturated ? j->lit << 1 : 0u;
    /* A tail can outlast a slot, and lights the flanks after a tail slot too.
     * A pulse in a flank is as bright as the lit slots: when saturated, its
     * brightest reading is within TAIL_READING of the brightest lit slot's;
     * under sparse sampling, where every pulse holds a reading wholly inside
     * it, at least as bright as the dimmest lit slot's. A flank is wider than a
     * window, and where a poll's quantum is a pulse's whole excess, the few
     * stalled readings elsewhere set the background low enough for a flank of
     * plain readings to sum past the bump; the readings themselves say no
     * pulse is there. */
    /* Flanks before the start that end inside the last byte's frame hold
     * its light, judged with it: a byte that follows on at once has the last
     * one's tail in its first flank (30 mA, the last byte's d7 lit). */
    int prior = 0;
    if (decoder->track_valid) {
        const uint32_t origin = l->t0 - (uint32_t)(2 * l->period - l->window + LEAD);
        while (prior < 2 && (int32_t)(origin + (uint32_t)((prior + 1) * l->period - l->window) - decoder->track_end) <= 0)
            prior++;
    }
    bool ranked = false;
    int32_t bq = 0, bd = 0, dq = 0, dd = 0;
    for (int f = prior; f <= SLOTS; ++f) {
        if (flank_excess[f] <= bump_max) continue;
        if (!ranked) {
            ranked = true;
            for (int k = 1; k < SLOTS - 1; ++k) {
                if (!(j->lit & (1u << k)) || s.bd[k] <= 0) continue;
                brighter(&bq, &bd, s.bq[k], s.bd[k]);
                if (dd == 0 || (int64_t)s.bq[k] * dd < (int64_t)dq * s.bd[k]) {
                    dq = s.bq[k];
                    dd = s.bd[k];
                }
            }
        }
        int32_t fq, fd;
        bool rose;
        flank_brightest(decoder, l, f, hint, &fq, &fd, &rose);
        /* A tail only falls: light after a lit slot that rose again from a
         * reading a tail's fraction of it is a pulse (a peer's bit 106
         * cycles early under a bright lamp: 196,608 in 55 cycles, three
         * before its window, after 5,603 in 456, read as the last bit's tail
         * and the bit dark). */
        if (((after_lit >> f) & 1u) && !(rose && !fainter(fq, fd, bq, bd, true, false, 0))) continue;
        const bool quiet = saturated ? fainter(fq, fd, bq, bd, true, false, 0)
                                     : sparse && fd > 0 && dd > 0 && (int64_t)fq * dd < (int64_t)dq * fd;
        if (!quiet) {
            j->verdict = 5;
            return;
        }
    }
    /* Inside a packet, where the byte's own flanks show the staircase (an
     * inner flank over half the pulled readings' poll range, quiet_hw), a lit
     * slot's best reading must also clear that range: at 4 uA under a
     * 40 uA-pp lamp a run of dark readings stepped up a class mid-byte
     * (63,544 in 484 cycles to 63,544 in 457, ~3500 each), its flanks to
     * 3,520, and a dark slot of three such readings summed 5,345 by a
     * line of 3,646. Not where the flanks are quiet: there a pulse split
     * across two readings holds no more in its best (a peer's 5,539, and
     * 2,968 of 5,935). The outer flanks border the bytes either side: the
     * next start's edge can come early into the last (848 by a range of
     * 763 put that 2,968 in doubt, and it settled dark). */
    int32_t class_hw = 0;
    if (decoder->track_valid && (int32_t)(l->t0 - decoder->track_end) < PACKET_GAP) {
        for (int f = 1; f < SLOTS; ++f) {
            if (flank_excess[f] > ir_mul_shr8(decoder->quiet_hw, s.d[2 * f])) {
                class_hw = decoder->quiet_hw;
                break;
            }
        }
    }
    j->verdict = settle_by_reading(decoder, hint, j, &s, &line, l, decoder->r_bg, margin, saturated, ambiguous, class_hw);
}

/* How well a lattice holds a byte: the charge it puts into lit pulse windows,
 * less what lands in windows it calls dark. Of lattices that hold none, one
 * whose only fault is a slot near the line ranks above the rest: inside a
 * packet it may still be the byte (decide_byte()). */
static int64_t score_of(const Judgement *j)
{
    int32_t half = j->line;
    int64_t score = 0;
    for (int k = 0; k < SLOTS; ++k) {
        int32_t e = j->e[k];
        score += e > half ? e : -(e > 0 ? e : -e);
    }
    if (j->verdict == 1) return score;
    if (j->verdict != 6) return score - SCORE_REJECT;
    /* Of lattices in doubt, one whose readings settle its slots in doubt
     * clearly reads one byte; the charge counts only among the rest. A byte
     * begins with a start: one whose start is in doubt holds less of a byte
     * than one in doubt elsewhere. A 100 Hz lamp's swing lit slot -1 of a
     * 5 uA byte's lattice in doubt, and a lattice a slot earlier took the
     * swing for its start and half the start pulse for d0, outscoring it by
     * the half pulse it counted lit. And at 5.8 uA under a 27 uA swing the
     * readings after a start stepped a poll darker together (the staircase),
     * the flank line tilted, and an indecisive lattice counted d0 lit by
     * charge, outscoring one whose readings settled it dark. */
    if (j->decisive) return score - SCORE_AMBIGUOUS;
    return score - SCORE_AMBIGUOUS - ((int64_t)1 << ((j->near & 2u) ? 37 : 36));
}

static void try_lattice(InfraredDecoder *decoder, Lattice *l, uint32_t hint, Lattice *best,
                        Judgement *best_j)
{
    Judgement j;
    judge(decoder, l, hint, &j);
    l->score = score_of(&j);
    if (l->score > best->score) {
        *best = *l;
        *best_j = j;
    }
}

/* A move of the lattice shifts slot k's window by dt0 + k dT. One that
 * shifts no window by an eighth of its length left every pulse inside its
 * window, with its edge jitter either side, before the move: the lattice read
 * the byte the move would read, and only its timing needs the move. */


static inline bool settled(int32_t dT, int32_t dt0, int32_t window)
{
    int32_t far = dt0 + 9 * dT;
    int32_t room = window / 8;
    return dt0 > -room && dt0 < room && far > -room && far < room;
}

static inline void nudge(const InfraredDecoder *decoder, Lattice *l, int32_t dT, int32_t dt0)
{
    int32_t T = l->period + dT;
    if (T < decoder->period_lo) T = decoder->period_lo;
    if (T > decoder->period_hi) T = decoder->period_hi;
    l->period = T;
    l->t0 += (uint32_t)dt0;
    l->nudged = true;
}

static void judge(InfraredDecoder *decoder, const Lattice *l, uint32_t hint, Judgement *j);

/* The last small move that puts the light mid-window, judged where it lands.
 * A move under an eighth of the window was taken not to change a slot, but
 * edge jitter (±135 cycles a pulse) can leave a pulse at its window's edge:
 * a start 160 late and a pulse 120 early, the pulse's three-trip reading
 * ended at the window's opening and the slot read dark; the move of -90 the
 * other slots asked for held it (joint #109, fresh draws). A move that reads
 * no byte where it lands is taken only for where it puts the next byte. */
static void settle(InfraredDecoder *decoder, uint32_t hint, Lattice *l, Judgement *j, int32_t dT, int32_t dt0)
{
    Lattice m = *l;
    nudge(decoder, &m, dT, dt0);
    /* Only a slot that holds part of a pulse can change: the edge cuts it.
     * Judged again only then, a clean byte costs no second sweep (judged
     * every time, the sweeps doubled and daylight's CPU went past its gate). */
    bool partial = false;
    for (int k = 0; k < SLOTS; ++k) {
        if (8 * j->e[k] > j->a && 4 * j->e[k] < 3 * j->a) partial = true;
    }
    if (partial && !j->by_reading && (m.t0 != l->t0 || m.period != l->period)) {
        Judgement mj;
        judge(decoder, &m, hint, &mj);
        if (mj.verdict == 1) {
            m.score = score_of(&mj);
            *l = m;
            *j = mj;
            return;
        }
    }
    nudge(decoder, l, dT, dt0);
}

/* The lit slots' light centroids fit as c + s k: s is how far the period is
 * off, c - W/2 how far the onset is from putting the light mid-window. False
 * if no lit slot past the start. */
static bool centroid_fit(const Judgement *j, int32_t window, int32_t *dT, int32_t *dt0)
{
    int32_t sk = 0, st = 0, skk = 0, skt = 0, n = 0;
    for (int k = 1; k < SLOTS - 1; ++k) {
        if (!(j->lit & (1u << k))) continue;
        int32_t t = j->light[k];
        sk += k;
        st += t;
        skk += k * k;
        skt += k * t;
        n++;
    }
    if (n == 0) return false;
    int32_t den = n * skk - sk * sk;
    int32_t slope2 = 0;  /* twice the slope, for rounding */
    if (n >= 3 && den > 0) {
        slope2 = 2 * (n * skt - sk * st) / den;
        /* A centroid errs by the readings' coarseness: a reading's length in
         * weak light, a poll's spacing (about 250 cycles) when the pad
         * saturates. The slope stands only if it is twice its standard error,
         * from the fit's own residuals; else the period is kept. */
        int32_t c = (2 * st - slope2 * sk) / (2 * n);
        int64_t ss = 0;
        for (int k = 1; k < SLOTS - 1; ++k) {
            if (!(j->lit & (1u << k))) continue;
            int32_t r = j->light[k] - c - (slope2 * k) / 2;
            ss += (int64_t)r * r;
        }
        /* slope^2 > 4 SE^2, SE^2 = ss / (n - 2) * n / den. */
        int64_t lhs = (int64_t)slope2 * slope2 * (n - 2) * den;
        if (lhs <= 16 * ss * n) slope2 = 0;
    }
    int32_t slope = slope2 == 0 ? 0 : (slope2 + (slope2 > 0 ? 1 : -1)) / 2;
    int32_t c2 = 2 * (st - (slope2 * sk) / 2) / n;
    int32_t shift2 = c2 - window;
    /* Each centroid lies in its window, so no fit asks to move a window by
     * more than half its length: the slope at most that over the slots. */
    int32_t most = window / 2 / (SLOTS - 2);
    *dT = slope < -most ? -most : (slope > most ? most : slope);
    *dt0 = (shift2 + (shift2 > 0 ? 1 : -1)) / 2;
    return true;
}

/* ---- Deciding ---------------------------------------------------------------
 * A transmitter may idle between bytes for as long as it likes (the stop slot
 * stretches), so each byte is found from its own start, as a UART finds it.
 * Inside a packet its bit period and pulse window are known, from the light of
 * the bytes before. A byte ends where its stop slot does. */

enum {
    /* The period follows the packet's bytes over this many. */
    TRACK_BYTES = 8
};

/* The onsets a pending byte may have: from the reading before the trigger
 * (a pulse split across two) to the trigger's crossing. */
static void onset_range(InfraredDecoder *decoder, uint32_t *lo, uint32_t *hi)
{
    const IrReading *tr = slot(decoder, decoder->trigger);
    uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    const IrReading *before = decoder->trigger > oldest ? slot(decoder, decoder->trigger - 1u) : tr;
    *lo = before->release - LEAD;
    *hi = tr->crossing;
}

/* Inside a packet a start cannot begin before the last byte's stop bit
 * ends: a UART frames each byte after the one before. A trigger that crosses
 * a quarter bit before that, more than the frame's placement and the
 * packet's period estimate can be off over ten bits, holds no start's light
 * (4 uA under a flickering lamp: a dark stop flank's reading cleared the
 * threshold, the search from it failed, and the packet was framed from a
 * data pulse). The scan forgets it, so the reading after may start a byte. */
static inline bool inside_last_frame(const InfraredDecoder *decoder, uint32_t crossing)
{
    return decoder->track_valid &&
           (int32_t)(crossing - (decoder->track_end + LEAD - (uint32_t)(decoder->track_period16 >> 6))) < 0;
}

/* A start seen: the byte's readings are all in once one crosses ten slow
 * bits past the trigger. */
static inline void start_pending(InfraredDecoder *decoder, uint32_t k)
{
    decoder->pending = true;
    decoder->trigger = k;
    decoder->horizon = slot(decoder, k)->crossing + 10u * BIT_MAX;
}

static inline bool lattice_ready(InfraredDecoder *decoder)
{
    return (int32_t)(slot(decoder, decoder->pushed - 1u)->crossing - decoder->horizon) > 0;
}

/* The onset across [lo, hi] at the period and window given; the best two. */
static void onset_grid(InfraredDecoder *decoder, uint32_t lo, uint32_t hi, uint32_t hint,
                       int32_t period, int32_t window, Lattice top[2])
{
    top[0].score = top[1].score = SCORE_NONE;
    /* A lattice holds its light mid-window: past the onset by up to half a
     * window. */
    int32_t span = (int32_t)(hi - lo) + window / 2;
    for (int32_t off = 0; off <= span; off += ONSET_STEP) {
        Lattice l = {lo + (uint32_t)off, period, window, 0, false};
        Judgement j;
        judge(decoder, &l, hint, &j);
        /* The whole byte ranks onsets: a reading longer than the window's
         * slack holds the start pulse whole for onsets across its length,
         * and only the later slots tell those apart. */
        l.score = score_of(&j);
        if (l.score > top[0].score) {
            top[1] = top[0];
            top[0] = l;
        } else if (l.score > top[1].score) {
            top[1] = l;
        }
    }
}

/* The period and onset from the light itself. Long readings hold a pulse
 * whole for any lattice that puts it anywhere in the window, so a family of
 * onsets and periods ties on charge; the light's centroids tell them apart: a
 * period off by dT moves slot k's light k dT along its window. Fit the lit
 * slots' centroids as c + s k, take s off the period and put the light in the
 * middle of the window, where it has the most room either side. */
static void refine(InfraredDecoder *decoder, uint32_t hint, Lattice *best, Judgement *bj)
{
    for (int pass = 0; pass < 3 && bj->verdict == 1 && !best->nudged; ++pass) {
        int32_t dT, dt0;
        if (!centroid_fit(bj, best->window, &dT, &dt0)) break;
        if (settled(dT, dt0, best->window)) {
            settle(decoder, hint, best, bj, dT, dt0);
            break;
        }
        Lattice l = *best;
        nudge(decoder, &l, dT, dt0);
        Judgement j;
        judge(decoder, &l, hint, &j);
        l.nudged = false;
        /* The charge ties across the family, within the background's noise:
         * a move that reads the same byte is kept for where it puts the
         * light; one that reads another byte must hold it better. But a
         * lattice whose light sits over a quarter window off its windows'
         * middle holds its pulses only in part: a window that opens inside a
         * pulse leaves the readings before to the flank, and a slot whose
         * pulse's readings fall either side of the opening reads dark. Where
         * the light's own lattice reads a byte only ambiguously, that is the
         * byte: inside a packet it goes on to the checksum, outside it is
         * dropped, never read off windows the light lies outside. */
        l.score = score_of(&j);
        if (j.verdict != 1 || (j.lit != bj->lit && l.score <= best->score)) {
            const int32_t room = best->window / 4;
            if (j.verdict == 6 && (dt0 < -room || dt0 > room)) {
                *best = l;
                *bj = j;
            }
            break;
        }
        *best = l;
        *bj = j;
    }
}

/* The lattice from where the light is. Seeded with the start's light (the
 * trigger reading, or the boundary of a pulse split across two) in the middle
 * of the start's window, each pass fits the lit slots' light centroids and
 * moves the lattice to put the light mid-window; the light's drift over the
 * slots corrects the period. A few passes settle where a grid of onsets
 * would take dozens of judgements. False if no pass holds a byte; then the
 * best pass whose slots in doubt its readings settle clearly, if any, with
 * verdict 6 (a packet's first byte may be it: decide_byte()). */
static bool seek_from(InfraredDecoder *decoder, uint32_t hint, Lattice *l, Judgement *j,
                      bool *start_seen)
{
    *start_seen = false;
    Lattice found = *l;
    Judgement fj;
    bool ok = false, doubt = false;
    for (int pass = 0; pass < SEEK_PASSES; ++pass) {
        judge(decoder, l, hint, j);
        l->nudged = false;
        l->score = score_of(j);
        if (j->verdict == 1) {
            found = *l;
            fj = *j;
            ok = true;
        } else if (!ok && j->verdict == 6 && j->decisive && (!doubt || l->score > found.score)) {
            found = *l;
            fj = *j;
            doubt = true;
        }
        if (!(j->lit & 2u) || j->a < decoder->slot_allow) break;
        *start_seen = true;
        int32_t dT, dt0;
        if (!centroid_fit(j, l->window, &dT, &dt0)) break;
        if (settled(dT, dt0, l->window)) {
            if (j->verdict == 1) settle(decoder, hint, &found, &fj, dT, dt0);
            break;
        }
        nudge(decoder, l, dT, dt0);
    }
    if (ok || doubt) {
        *l = found;
        *j = fj;
    }
    return ok;
}

/* Where the start pulse's light is: the centroid of the excess charge of the
 * readings that hold it, from the trigger (or the reading before, if the pulse
 * split across the two) while they stay clear of the noise, over at most the
 * longest pulse's light, and always the reading after the first lit one,
 * which holds the rest of a split pulse (on a slow pad it begins a whole
 * reading after the first one did). A reading's middle stands for where its light fell; a strong
 * pulse trips the pad in its first cycles and the readings after it are short,
 * so a long trigger reading that only crossed as the pulse began weighs no
 * more than its charge. */
static uint32_t start_light(InfraredDecoder *decoder)
{
    const IrReading *tr = slot(decoder, decoder->trigger);
    uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    const int32_t floor = decoder->q_v_allow;
    const int32_t bg = decoder->r_bg;
    uint32_t i = decoder->trigger;
    uint32_t first = i;
    if (tr->x > floor) {
        /* The reading before holds the rest of a pulse the dead time split
         * if it stands over the noise, not the floor: on a slow pad a start
         * put 2,735 there (the noise's 999th per mille 1,484, the floor
         * 3,334) and 6,496 in the trigger, and centred on the trigger alone
         * the lattice sat 343 late, its d0 (124 early by its edge) lit the
         * flank before its window, and the packet's first byte was lost. */
        const int32_t noise = decoder->noise_q999 >> NOISE_FRAC_BITS;
        if (i > oldest && slot(decoder, i - 1u)->x > (noise > 0 ? noise : floor)) i--;
    } else {
        /* A trigger the scan's background, since moved on by the byte
         * before, no longer holds lit: the tail of a 30 mA pulse decaying
         * over the readings before the start. The light starts at the first
         * reading after it that is lit. */
        for (uint32_t k = i + 1u; k < decoder->pushed && (int32_t)(slot(decoder, k)->release - tr->crossing) <= LONGEST_LIGHT; ++k) {
            const IrReading *r = slot(decoder, k);
            const int32_t d = (int32_t)(r->crossing - r->release);
            const int32_t x = k < decoder->scanned ? r->x : r->q - r->u - background_charge(bg, d, r->gap);
            if (x > floor) {
                i = first = k;
                break;
            }
        }
    }
    const uint32_t base = slot(decoder, i)->release;
    const uint32_t from = slot(decoder, first)->release;
    const uint32_t second = i + 1u;
    int64_t sxt = 0, sx = 0;
    for (; i < decoder->pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        int32_t d = (int32_t)(r->crossing - r->release);
        int32_t at = (int32_t)(r->release - base) + d / 2;
        if (i > second && (int32_t)(r->release - from) > LONGEST_LIGHT) break;
        int32_t x = i < decoder->scanned ? r->x : r->q - r->u - background_charge(bg, d, r->gap);
        /* The reading after the first lit one counts however faint: past
         * the dead time it holds what is left of a split start (a slow
         * retail peer's start, 4,512 in one reading and the rest after 105
         * blind cycles, centred on the first alone, 280 early). */
        const bool last = i > first && x <= floor;
        if (last && i != second) break;
        if (x > 0) {
            sxt += (int64_t)x * at;
            sx += x;
        }
        if (last) break;
    }
    if (sx <= 0) return tr->release + (tr->crossing - tr->release) / 2u;
    return base + (uint32_t)(sxt / sx);
}

/* The onset that centres the most light between from and to in a start
 * window: two adjacent readings (a pulse split by the dead time lies in two)
 * whose charge most exceeds the line through the readings either side, as a
 * rate. A lamp's flicker is a straight line over four readings (a 100 Hz
 * half cycle is 2.4 million cycles), where the background the scan followed
 * may sit 1,200 off it. False if no pair holds half the packet's pulse. */
static bool gap_start(InfraredDecoder *decoder, uint32_t hint, uint32_t from, uint32_t to, uint32_t *t0)
{
    int32_t best = decoder->byte_amplitude / 2;
    bool found = false;
    const uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    uint32_t first = first_after(decoder, hint, from);
    if (first <= oldest) first = oldest + 1u;
    for (uint32_t i = first; i + 2u < decoder->pushed; ++i) {
        const IrReading *a = slot(decoder, i - 1u), *b = slot(decoder, i), *c = slot(decoder, i + 1u),
                        *e = slot(decoder, i + 2u);
        if ((int32_t)(c->release - to) > 0) break;
        /* Rates of the outer two (charge a cycle, 8 fraction bits). */
        const int32_t da = (int32_t)(a->crossing - a->release), de = (int32_t)(e->crossing - e->release);
        const int32_t db = (int32_t)(b->crossing - b->release), dc = (int32_t)(c->crossing - c->release);
        if (da <= 0 || de <= 0 || db <= 0 || dc <= 0) continue;
        const int32_t ra = (int32_t)(((int64_t)(a->q - a->u) << 8) / da);
        const int32_t re = (int32_t)(((int64_t)(e->q - e->u) << 8) / de);
        const int32_t rate = (ra + re) / 2;
        const int32_t xb = b->q - b->u - ir_mul_shr8(rate, db), xc = c->q - c->u - ir_mul_shr8(rate, dc);
        const int32_t sum = (xb > 0 ? xb : 0) + (xc > 0 ? xc : 0);
        if (sum > best) {
            best = sum;
            found = true;
            const uint32_t mb = b->release + (uint32_t)db / 2u, mc = c->release + (uint32_t)dc / 2u;
            const int32_t w0 = xb > 0 ? xb : 0, w1 = xc > 0 ? xc : 0;
            *t0 = mb + (uint32_t)(((int64_t)(mc - mb) * w1) / (w0 + w1)) + (uint32_t)(LEAD - decoder->track_window / 2);
        }
    }
    return found;
}

static bool seek(InfraredDecoder *decoder, uint32_t hint, Lattice *l, Judgement *j, bool *start_seen)
{
    l->t0 = start_light(decoder) + (uint32_t)(LEAD - l->window / 2);
    return seek_from(decoder, hint, l, j, start_seen);
}

/* A packet's first byte: the onset across the start readings at the nominal
 * period, then the period at the best two onsets, then the pulse window. */
static void acquire(InfraredDecoder *decoder, uint32_t lo, uint32_t hi, uint32_t hint,
                    Lattice *best, Judgement *bj)
{
    Lattice seeded = {0, BIT_NOMINAL, WINDOWS[1], 0, false};
    Judgement sj;
    bool start_seen;
    Lattice top[2];
    top[0].score = top[1].score = SCORE_NONE;
    if (seek(decoder, hint, &seeded, &sj, &start_seen)) {
        *best = seeded;
        *bj = sj;
    } else if (start_seen || decoder->prev_s > 3 * decoder->q_v_allow) {
        if (sj.verdict == 6 && sj.decisive) {
            *best = seeded;
            *bj = sj;
        }
        /* A start the light's centroids could not place, or a trigger well
         * clear of the noise: search for it. */
        COST(COST_TRACKED_FITS, 1);
        onset_grid(decoder, lo, hi, hint, BIT_NOMINAL, WINDOWS[1], top);
    } else {
        /* No start where the trigger is: noise. */
        bj->verdict = 2;
        return;
    }
    for (int c = 0; c < 2; ++c) {
        if (top[c].score == SCORE_NONE) continue;
        Lattice l = top[c];
        Judgement j;
        bool seen;
        const bool ok = seek_from(decoder, hint, &l, &j, &seen);
        if ((ok || (j.verdict == 6 && j.decisive)) && l.score > best->score) {
            *best = l;
            *bj = j;
        }
    }
    if (best->score < SCORE_VALID) return;
    /* The shortest pulse window that holds the byte nearly as well as the longest. */
    Lattice base = *best;
    Lattice by_w[WINDOW_COUNT];
    Judgement j_w[WINDOW_COUNT];
    int64_t top_score = SCORE_NONE;
    for (int w = 0; w < WINDOW_COUNT; ++w) {
        by_w[w] = base;
        by_w[w].window = WINDOWS[w];
        judge(decoder, &by_w[w], hint, &j_w[w]);
        by_w[w].nudged = false;
        by_w[w].score = score_of(&j_w[w]);
        if (by_w[w].score > top_score) top_score = by_w[w].score;
    }
    for (int w = 0; w < WINDOW_COUNT; ++w) {
        if (j_w[w].verdict == 1 && 10 * by_w[w].score >= 9 * top_score) {
            *best = by_w[w];
            *bj = j_w[w];
            break;
        }
    }
    refine(decoder, hint, best, bj);
}

/* A byte inside a packet: its period and window are the packet's. Seeded
 * first from the start the scan saw. If that lattice holds no byte, the scan
 * may have missed the start (a pulse that crossed during a stall at the
 * pull-down's switch is too uncertain to trigger) and seen a data pulse: then
 * from where the last byte ended, as a packet's bytes usually follow on, and
 * last across every onset since the last byte. */
static void frame(InfraredDecoder *decoder, uint32_t lo, uint32_t hi, uint32_t hint, Lattice *best,
                  Judgement *bj)
{
    int32_t T = (decoder->track_period16 + 8) >> 4;
    Lattice seeded = {0, T, decoder->track_window, 0, false};
    bool start_seen;
    /* The seek centres the start's light in its window, so its onset may
     * precede the start's readings; it must only not fall inside the last
     * byte. */
    uint32_t earliest = decoder->track_end - (uint32_t)decoder->track_window / 2u;
    Lattice next = {decoder->track_end + LEAD, T, decoder->track_window, 0, false};
    Judgement nj;
    if (seek(decoder, hint, &seeded, bj, &start_seen) && (int32_t)(seeded.t0 - earliest) >= 0) {
        /* A packet's bytes follow on. Where the start seen lies half a slot
         * or more past the onset of the byte that would follow on, the scan
         * may have missed that byte's start (a start pulse split across the
         * sampler's dead time can leave neither half over the threshold) and
         * triggered on one of its data pulses, from which a lattice can hold
         * a byte too, framed inside the real one. The byte that follows on
         * then holds one, with the packet's light (half the last byte's
         * charge or more); after a gap its start window is dark, or holds
         * noise: on a slow pad in the dark (0.3 uA) one window held 2,353
         * over a slot floor of 1,344 against a packet at 129,000, and the
         * byte went in as 0x55, every byte after it shifted. */
        if ((int32_t)(seeded.t0 - next.t0) >= T / 2 && (int32_t)(next.t0 - hi) < 0 &&
            seek_from(decoder, hint, &next, &nj, &start_seen) && (int32_t)(next.t0 - earliest) >= 0 &&
            2 * nj.a >= decoder->byte_amplitude && 4 * nj.e[1] >= 3 * decoder->byte_amplitude) {
            *best = next;
            *bj = nj;
            return;
        }
        *best = seeded;
        return;
    }
    if ((int32_t)(next.t0 - hi) < 0 &&
        seek_from(decoder, hint, &next, &nj, &start_seen) && (int32_t)(next.t0 - earliest) >= 0) {
        *best = next;
        *bj = nj;
        return;
    }
    COST(COST_TRACKED_FITS, 1);
    memset(bj, 0, sizeof(*bj));
    Lattice top[2];
    if ((int32_t)(lo - earliest) > 0) lo = earliest;
    onset_grid(decoder, lo, hi, hint, T, decoder->track_window, top);
    for (int c = 0; c < 2; ++c) {
        if (top[c].score == SCORE_NONE) continue;
        Lattice l = top[c];
        Judgement j;
        bool seen;
        const bool ok = seek_from(decoder, hint, &l, &j, &seen);
        if ((ok || (j.verdict == 6 && j.decisive)) && l.score > best->score) {
            *best = l;
            *bj = j;
        } else {
            try_lattice(decoder, &top[c], hint, best, bj);
        }
    }
    if (best->score < SCORE_VALID) return;
    refine(decoder, hint, best, bj);
}

/* Light that holds its level past the longest pulse's light is a lamp
 * switching or a dimmer's edge, not a start: after a pulse the light falls
 * back toward the background (a diode's tail begins under a fifth of the
 * pulse and decays). Readings after the trigger that stay lit, at light rates
 * within a factor of two of each other, until one begins past that light, are
 * a level, the one the scan's own rule would find; the scan then takes it as
 * the background. Judged as a start, its light would lift every slot of the
 * lattice, a dimmer's edge a few bits before a packet would frame its first
 * byte a slot early, and a search in it would cost dozens of judgements per
 * edge of a 4 kHz dimmer. */
/* A trip that crossed by the first read after its release crossed anywhere
 * in that time: its light is bounded only from below. At 30 mA a pulse's
 * readings and its tail's both clip at ~6 cycles a trip and read within a
 * factor two of each other, the tail a fortieth of the pulse. */
static inline bool clipped(const IrReading *r)
{
    const int32_t n = r->q > IR_Q_SCALE ? r->q / IR_Q_SCALE : 1;
    return (int32_t)(r->crossing - r->release) / n - (r->gap / n >> 1) < IN_LOOP_MIN;
}

static bool held_level(InfraredDecoder *decoder)
{
    const IrReading *tr = slot(decoder, decoder->trigger);
    const int32_t bg = decoder->r_bg, thresh = decoder->scan_thresh;
    int32_t least = INT32_MAX, most = 0;
    unsigned n = 0;
    for (uint32_t i = decoder->trigger + 1u; i < decoder->pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        int32_t d = (int32_t)(r->crossing - r->release);
        int32_t x = r->q - r->u - background_charge(bg, d, r->gap);
        if (x <= thresh) return false;
        /* A clipped reading's rate says nothing of a level. */
        if (clipped(r)) continue;
        int32_t rate = reading_rate(x, d);
        if (rate < least) least = rate;
        if (rate > most) most = rate;
        if (++n >= 3u && (int32_t)(r->release - tr->crossing) > LONGEST_LIGHT) break;
    }
    return n >= 3u && 2 * least >= most;
}
/* A packet skips no byte: where the byte found starts a whole byte or more
 * past the one that would follow on, a byte may have come between whose
 * start the scan missed. One with no pulse but its start has nothing else
 * to trigger on, and the dead time can take a third of a weak start's charge
 * (4.8 uA under a 21% flicker: halves of 2,459 and 1,742 against a threshold
 * of 4,464). Its start is the most light in the gap. The byte holds its
 * start alone: the slot floor, learned while the background lags the lamp,
 * may stand above the start the line through its neighbours shows plainly
 * (90% flicker: a start of 5,063 under a floor of 5,208, its neighbours a
 * poll step from the line). Only for a byte of the packet's light: after a
 * packet every trigger of the noise is in it, and the search reads the
 * whole gap (in daylight a thousand readings a trigger stalled CPU0 8 ms). */
static void missed_byte(InfraredDecoder *decoder, uint32_t hint, uint32_t earliest, Lattice *best, Judgement *bj)
{
    const int32_t T = (decoder->track_period16 + 8) >> 4;
    const uint32_t next0 = decoder->track_end + LEAD;
    if (!(bj->verdict == 1 || bj->verdict == 6) || 2 * bj->a < decoder->byte_amplitude ||
        (int32_t)(best->t0 - next0) < 9 * T)
        return;
    Lattice g = {0, T, decoder->track_window, 0, false};
    if (!gap_start(decoder, hint, next0 - LEAD, best->t0 - 9u * (uint32_t)T, &g.t0) ||
        (int32_t)(g.t0 - earliest) < 0 || (int32_t)(g.t0 + 10u * (uint32_t)T - best->t0) > T / 2)
        return;
    Judgement gj;
    bool seen;
    seek_from(decoder, hint, &g, &gj, &seen);
    /* By the packet's light: its start half the packet's or more, every
     * other slot under half (a slow pad's 769-cycle reading spans the start's
     * window and the next: bit 0 at 2,591 by a packet at 6,705, lit by the
     * byte's own line). */
    const int32_t amp = decoder->byte_amplitude;
    if (g.t0 == 0u || 2 * gj.e[1] < amp) return;
    for (int k = 0; k < SLOTS; ++k)
        if (k != 1 && 2 * gj.e[k] >= amp) return;
    gj.verdict = 1;
    gj.lit = 2u;
    gj.a = gj.e[1];
    *best = g;
    *bj = gj;
}

_Static_assert(sizeof(((InfraredDecoder *)0)->lone_e) == SLOTS * sizeof(int32_t), "lone_e holds a byte's slots");

/* Keep a first byte turned down, for a packet to vouch for. */
static void keep_first(InfraredDecoder *decoder, const Lattice *l, const Judgement *j)
{
    decoder->lone_valid = true;
    decoder->lone_t0 = l->t0;
    decoder->lone_period = l->period;
    decoder->lone_window = l->window;
    for (int k = 0; k < SLOTS; ++k) decoder->lone_e[k] = j->e[k];
}


static bool __attribute__((noinline))
decide_byte(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    COST(COST_DECIDES, 1);
    uint32_t lo, hi;
    onset_range(decoder, &lo, &hi);
    uint32_t hint = decoder->trigger;
    Lattice best = {0, 0, 0, SCORE_NONE, false};
    Judgement bj;
    memset(&bj, 0, sizeof(bj));
    const IrReading *tr = slot(decoder, decoder->trigger);
    bool in_packet = decoder->track_valid && (int32_t)(tr->crossing - decoder->track_end) < PACKET_QUIET;
    bool recent = false;
    if (!in_packet && decoder->beyond && decoder->track_valid && (int32_t)(tr->crossing - decoder->track_end) < PACKET_GAP) {
        /* A pulse lies in two readings. Once a packet: a loose contact's
         * spikes, each with the packet's light, took tracked fits one after
         * another and stalled CPU0. */
        const int32_t before = decoder->trigger > 0u ? slot(decoder, decoder->trigger - 1u)->x : 0;
        in_packet = 2 * (tr->x + (before > 0 ? before : 0)) >= decoder->byte_amplitude;
        decoder->beyond = !in_packet;
    }
    if (!in_packet && held_level(decoder)) {
        /* Not a start: the scan takes the level from the reading after. */
        decoder->pending = false;
        decoder->scanned = decoder->trigger + 1u;
        return false;
    }
    /* A packet's bytes share their sender's clock. One byte's light fits its
     * period to a few cycles a bit at best, and saturated pulses' centroids,
     * placed by polls ~250 cycles apart and moved by their tails, can pass
     * the fit's own test by chance (30 mA: one byte fit 2060 in a packet at
     * 2097, its last slots' windows then 300 cycles early, over the tail of
     * the pulse before). Once three bytes have set the packet's period a byte
     * moves within a 128th of it, past that period's own error. */
    decoder->period_lo = BIT_MIN;
    decoder->period_hi = BIT_MAX;
    if (in_packet && decoder->track_bytes >= 3u) {
        const int32_t T = (decoder->track_period16 + 8) >> 4;
        decoder->period_lo = T - T / 128;
        decoder->period_hi = T + T / 128;
    }
    if (in_packet) {
        COST(COST_TRACKED, 1);
        /* No byte starts inside the last one, whose lattice sits to within
         * its light's spread: half a window. */
        uint32_t earliest = decoder->track_end - (uint32_t)decoder->track_window / 2u;
        if ((int32_t)(lo - earliest) < 0) lo = earliest;
        if ((int32_t)(hi - lo) < 0) hi = lo;
        frame(decoder, lo, hi, hint, &best, &bj);
        missed_byte(decoder, hint, earliest, &best, &bj);
    } else {
        recent = decoder->track_valid && (int32_t)(tr->crossing - decoder->track_end) < PACKET_GAP;
        decoder->track_valid = false;
        acquire(decoder, lo, hi, hint, &best, &bj);
    }
    int verdict = best.score >= SCORE_VALID ? bj.verdict : (bj.verdict ? bj.verdict : 2);
#ifdef IR_DECODER_TRACE
    IR_LATTICE_TRACE(decoder, best.t0, best.period, bj.e, bj.a, verdict);
#endif
    /* Inside a packet a byte goes on to the checksum: the line is the likelier
     * reading of a slot near it, where dropping the byte loses the packet for
     * certain. Its pulses must be the packet's (half the last byte's charge or
     * more), which a start the noise makes seldom is. A packet's first byte
     * has no packet to measure by: it goes on only where the readings settle
     * every slot in doubt clearly (4 uA under a flickering lamp: a pulse the
     * dead time split summed 3600 by a line of 3500, its best reading with
     * the lit slots'). */
    if (verdict == 6) {
        /* The byte's charge without the slots in doubt: a dark slot taken
         * lit drags the mean (a start at 25,720 and a dark slot at 3,896
         * averaged 14,808 in a packet at 35,439). */
        int32_t sum = 0, n = 0;
        for (int k = 1; k < SLOTS - 1; ++k) {
            if ((bj.settled & bj.lit & (1u << k)) && !((bj.near >> k) & 1u)) {
                sum += bj.e[k];
                n++;
            }
        }
        if (n) bj.a = sum / n;
        /* And a first byte in doubt only if every pulse clears what its
         * window's polls alone show: the ripple (1 mV, its period four bits)
         * moved a start's readings and a data slot's a step each, 4,567 in
         * both, and the readings settled the doubt clearly, read 0x5d. */
        bool clears = true;
        if (!in_packet) {
            const int32_t steps = start_steps(decoder, &best, hint);
            for (int k = 1; k < SLOTS - 1; ++k) {
                if ((bj.settled & (1u << k)) && bj.e[k] <= steps) clears = false;
            }
        }
        if (n && (in_packet ? 2 * bj.a >= decoder->byte_amplitude : bj.decisive && clears)) {
            verdict = 1;
            bj.lit = bj.settled;
        } else if (!in_packet && best.t0 != 0u && (bj.lit & 2u)) {
            keep_first(decoder, &best, &bj);
        }
    }
    /* Inside a packet a byte with the packet's light is measured by it, not
     * by its start window's polls (nine slots at 11,180-14,008 in a packet at
     * 12,635, its start window's merged trips' polls 12,422 or more at 60 uA:
     * turned down, and the packet's framing lost for 20 bytes). */
    if (verdict == 1 && !bj.by_reading && !(in_packet && 2 * bj.a >= decoder->byte_amplitude) &&
        bj.a < start_quantization(decoder, &best, hint))
        verdict = 2;
    /* A packet's first byte whose only light is its start rests on one
     * window: that light must clear what the window's polls alone show. A
     * PFM spike (32 mV) moved one reading by six cycles, 1.5 steps of the
     * pull-down's poll, and the rail's ripple moves a run of readings by a
     * step each: either laid a lone start over the slot floor, read 0x55.
     * Not every slot of a first byte: at 4 uA under a 20 uA lamp a split
     * pulse holds less than its window's steps. */
    if (verdict == 1 && !in_packet && bj.lit == 2u && bj.e[1] <= start_steps(decoder, &best, hint)) {
        verdict = 2;
        keep_first(decoder, &best, &bj);
    }
    /* And a first byte none of whose readings holds more than its poll's
     * step: the staircase alone laid it (a 25% step of a 15 uA lamp on a
     * strongly pulled pad moved readings of 457 cycles to 453 a few at a
     * time, a step of 4,171 each, and laid 0x56 of a start and two data
     * slots over a slot floor of 2,690). */
    if (verdict == 1 && !in_packet) {
        bool beyond = false;
        for (int k = 1; k < SLOTS - 1 && !beyond; ++k)
            if ((bj.lit & (1u << k)) && beyond_steps(decoder, &best, hint, k)) beyond = true;
        if (!beyond) {
            verdict = 2;
            keep_first(decoder, &best, &bj);
        }
    }
    if (verdict == 1 && !in_packet && decoder->foreign_seen &&
        (int32_t)(tr->crossing - decoder->foreign_until) < 0 && bj.lit == 2u) {
        verdict = 8;
    }
    decoder->pending = false;
    if (verdict != 1) {
        /* Not a byte: look for a start from the reading after this one. Inside
         * a packet, a pulse no frame holds (a reading well clear of the noise,
         * three floors past its poll's step) leaves the framing unknown: a later
         * start could be a pulse inside a byte, so starts wait until the line
         * has been dark for a whole frame. Not if the light held its level:
         * that is the background stepping, which the scan takes from the
         * reading after. Only then: on a slow pad a reading spans most of the
         * dark between two pulses, and a byte of consecutive pulses can look
         * held over a pulse's light. */
        if (in_packet && decoder->prev_s - poll_step(decoder, tr) > 3 * decoder->q_v_allow && !held_level(decoder)) {
            decoder->resync = true;
            decoder->resync_until = tr->crossing + 10u * BIT_MAX;
            decoder->track_valid = false;
        }
        decoder->scanned = decoder->trigger + 1u;
        return false;
    }
    /* A byte opening a packet vouches for the first byte turned down one
     * byte and up to two idles before it: that was the packet's first byte,
     * its slots lit where they hold half this byte's light. A first byte has
     * no packet to measure it by and is held to more: a lone start must
     * clear its window's polls (#198: a real 8.4 uA 0x55 held 9,261 under
     * 14,260), a doubt must settle (#764: a slow pad's 745-cycle readings
     * left most slots of a 4.7 uA 0x55 with no reading inside, its start at
     * 7,099 and two dark slots at 3,002 and 2,187 under a line of 1,728).
     * It goes first; the scan takes this byte's trigger again. */
    /* A byte opening a packet within two idles and a byte of the last one
     * belongs to it, if a byte lies between: the search reads the whole gap,
     * so only for a byte that will go on (in daylight noise lays a lattice
     * every few triggers after a packet, and the searches held CPU0 off the
     * ring for a thousand readings). The byte found goes first. */
    if (recent) {
        const uint32_t was = best.t0;
        missed_byte(decoder, hint, decoder->track_end - (uint32_t)decoder->track_window / 2u, &best, &bj);
        if (best.t0 != was) {
            decoder->track_valid = true;
            in_packet = true;
        }
    }
    if (!in_packet && decoder->lone_valid) {
        const int32_t T = decoder->lone_period, half = bj.a / 2;
        const int32_t after = (int32_t)(best.t0 - decoder->lone_t0);
        const int32_t *e = decoder->lone_e;
        if (after >= 10 * T - T / 2 && after <= 10 * T + 2 * IDLE_MAX + T / 2 && half > 0 && e[1] >= half &&
            e[0] < half && e[SLOTS - 1] < half && best.period - T <= T / 64 && T - best.period <= T / 64) {
            uint32_t lit = 0;
            int32_t sum = 0, n = 0;
            for (int k = 1; k < SLOTS - 1; ++k) {
                if (e[k] >= half) {
                    lit |= 1u << k;
                    sum += e[k];
                    n++;
                }
            }
            best.t0 = decoder->lone_t0;
            best.period = T;
            best.window = decoder->lone_window;
            bj.lit = lit;
            bj.a = sum / n;
            bj.flank_rate = -1;
        }
    }
    decoder->lone_valid = false;
    uint8_t dark = 0;
    for (int i = 0; i < 8; ++i) {
        if (!(bj.lit & (1u << (2 + i)))) dark |= (uint8_t)(1u << i);
    }
    byte->value = dark ^ 0xaau;
    byte->errors = 0;
    byte->completed_cycle = best.t0 + 9u * (uint32_t)best.period + (uint32_t)best.period / 2u;
    decoder->byte_amplitude = bj.a;
    /* The packet's period, from its bytes' light. */
    if (!in_packet) {
        decoder->track_valid = true;
        decoder->track_bytes = 0;
        decoder->track_period16 = best.period << 4;
        decoder->track_window = best.window;
    }
    uint32_t n = ++decoder->track_bytes;
    if (n > TRACK_BYTES) n = TRACK_BYTES;
    decoder->track_period16 += ((best.period << 4) - decoder->track_period16) / (int32_t)n;
    decoder->track_end = best.t0 + 10u * (uint32_t)best.period - LEAD;
    decoder->beyond = true;
    /* Readings through the stop slot's pulse window belong to this byte. */
    uint32_t stop_end = best.t0 + 9u * (uint32_t)best.period - LEAD + (uint32_t)best.window;
    uint32_t i = decoder->trigger + 1u;
    while (i < decoder->pushed && (int32_t)(slot(decoder, i)->crossing - stop_end) <= 0) i++;
    /* A byte that followed on and ended before the trigger (frame(): the
     * scan missed its start, or turned it down) leaves the trigger's own
     * start still to read: the scan takes it again, against the background
     * that byte hands on. Under a 100 Hz lamp's swing a 5.4 uA byte was
     * turned down with its stop lit, read at the next trigger as the byte
     * that followed on, and the trigger's own byte was lost. */
    decoder->scanned = (int32_t)(tr->crossing - stop_end) > 0 ? decoder->trigger : i;
    /* The pooled flanks carry on as the scan's background. The dimmest flank
     * of a saturating byte carries on only above the scan's own: a tail adds
     * light the scan must not take for a start, but the least of a few flanks
     * that each hold a reading or two of a quantized pad also runs low, and
     * taken below the scan's background it would make the quiet readings
     * after the byte look lit and teach the noise floors light that is not
     * there. */
    if (bj.flank_rate >= 0 && (bj.a < 2 * IR_Q_SCALE || bj.flank_rate > decoder->r_bg)) {
        set_background(decoder, bj.flank_rate);
        decoder->r_trend = (int32_t)(((int64_t)bj.flank_slope * decoder->quiet_d) >> 12);
        decoder->bg_settling = true;
    }
    decoder->prev_s = NO_PREVIOUS;
    decoder->x1 = decoder->x2 = 0;
    decoder->settled_cycle = slot(decoder, i - 1u)->crossing;
    decoder->last_lit_crossing = decoder->settled_cycle;
    decoder->lit_seen = true;
    return true;
}

/* Scan and decide what the readings pushed so far allow. */
static bool advance(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    for (;;) {
        if (decoder->pending) {
            if (!lattice_ready(decoder)) {
                /* Readings outrunning the ring: drop the start. */
                if (decoder->pushed - decoder->trigger >= INFRARED_READING_RING - 16u) {
                    decoder->pending = false;
                    decoder->scanned = decoder->trigger + 1u;
                    continue;
                }
                return false;
            }
            if (decide_byte(decoder, byte)) return true;
            continue;
        }
        if (decoder->scanned == decoder->pushed) return false;
        uint32_t k = decoder->scanned++;
        if (!scan_one(decoder, slot(decoder, k))) continue;
        if (inside_last_frame(decoder, slot(decoder, k)->crossing)) decoder->prev_s = NO_PREVIOUS;
        else start_pending(decoder, k);
    }
}

static bool INFRARED_FAST_CODE __attribute__((noinline))
reject(InfraredDecoder *decoder, uint32_t cycle, uint8_t error, InfraredDecodedByte *byte)
{
    reset_ring(decoder);
    byte->completed_cycle = cycle;
    byte->value = 0;
    byte->errors = error;
    return true;
}

/* ---- Entry points ---------------------------------------------------------- */

void infrared_decoder_measure_noise(InfraredDecoder *decoder,
                                    const InfraredObservation *observations, unsigned count)
{
    if (!observations || count < 16u) return;
    ir_calibrate_r_pd(decoder, observations, count);
    decoder->background_ready = false;
    decoder->measuring = true;
    decoder->noise_q999 = 0;
    decoder->noise_s999 = 0;
    decoder->noise_b999 = 0;
    decoder->noise_sb999 = 0;
    set_floor(decoder);
    decoder->lit_seen = false;
    reset_ring(decoder);
    /* Start the background at the startup readings' median rate, so the
     * follower's settling does not read as light and lift the noise floor. */
    int32_t rates[64];
    unsigned n = 0, step = count > 64u ? count / 64u : 1u;
    for (unsigned i = 0; i < count && n < 64u; i += step) {
        const InfraredObservation *o = &observations[i];
        if ((o->flags & ~INFRARED_OBSERVATION_TRIPS_MASK) || o->duration == 0u ||
            o->duration > INFRARED_MAX_OBSERVATION_CYCLES) continue;
        push(decoder, o);
        const IrReading *last = slot(decoder, decoder->pushed - 1u);
        rates[n++] = reading_rate(last->q, (int32_t)(last->crossing - last->release));
    }
    reset_ring(decoder);
    if (n) {
        ir_sort_i32(rates, n);
        set_background(decoder, rates[n / 2u]);
        forget_paths(decoder);
    }
    for (unsigned i = 0; i < count; ++i) {
        const InfraredObservation *o = &observations[i];
        if ((o->flags & ~INFRARED_OBSERVATION_TRIPS_MASK) || o->duration == 0u ||
            o->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
            reset_ring(decoder);
            continue;
        }
        push(decoder, o);
        scan_one(decoder, slot(decoder, decoder->scanned));
        decoder->scanned++;
    }
    decoder->background_ready = true;
    decoder->measuring = false;
    reset_ring(decoder);
}

bool INFRARED_FAST_CODE infrared_decoder_consume(InfraredDecoder *decoder,
                                                 const InfraredObservation *observations,
                                                 unsigned count, unsigned *consumed,
                                                 InfraredDecodedByte *byte)
{
    unsigned index = 0;
    /* A capture that begins more than a byte after the scan's last reading
     * (a transmission came between) measures the background afresh from its
     * first reading. The scan's is as old as the gap, over which a hand or a
     * lamp moves the light by more than the noise, and the follower would take
     * eight readings to close the difference while the noise floors learned
     * it as noise. */
    bool seed = decoder->pushed == 0u;
    while (index < count) {
        const InfraredObservation *obs = &observations[index++];
        uint8_t flags = obs->flags;
        if (__builtin_expect((flags & ~INFRARED_OBSERVATION_TRIPS_MASK) != 0u ||
                                 obs->floating_blocks != decoder->floating_blocks, 0)) {
            if (flags & INFRARED_ERROR_ACQUISITION_GAP) {
                *consumed = index;
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
            }
            if (flags & INFRARED_ERROR_OVERRUN) {
                *consumed = index;
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_OVERRUN, byte);
            }
            /* A rearm or a window change starts another capture: the readings
             * before it do not continue into this one. The background carries. */
            decoder->floating_blocks = obs->floating_blocks;
            reset_ring(decoder);
            seed = true;
        }
        uint16_t dur = obs->duration;
        if (__builtin_expect((uint32_t)(dur - 1u) >= INFRARED_MAX_OBSERVATION_CYCLES, 0)) {
            *consumed = index;
            return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
        }
        IrReading *pushed = push(decoder, obs);
        COST(COST_READINGS, 1);
        if (__builtin_expect(seed, 0)) {
            seed = false;
            const IrReading *r = slot(decoder, decoder->pushed - 1u);
            if (decoder->background_ready && (int32_t)(r->release - decoder->settled_cycle) > 10 * BIT_MAX) {
                set_background(decoder, reading_rate(r->q, (int32_t)(r->crossing - r->release)));
                forget_paths(decoder);
            }
        }
#ifdef IR_INGEST_ONLY
        /* Measurement build: the least any decoder does per reading, converting
         * it to charge and adding it to running totals. Decodes nothing. */
        {
            const IrReading *r = slot(decoder, decoder->pushed - 1u);
            decoder->x1 += r->q;
            decoder->x2 += (int32_t)(r->crossing - r->release);
            continue;
        }
#endif
        /* Between bytes each reading is scanned as it arrives. */
        if (__builtin_expect(!decoder->pending, 1)) {
            if (__builtin_expect(decoder->scanned + 1u == decoder->pushed, 1)) {
                uint32_t k = decoder->scanned++;
                if (!scan_one(decoder, pushed)) continue;
                start_pending(decoder, k);
            }
        } else if (!lattice_ready(decoder) &&
                   decoder->pushed - decoder->trigger < INFRARED_READING_RING - 16u) {
            /* A byte in flight: nothing to do until its readings are in. */
            continue;
        }
        if (advance(decoder, byte)) {
            *consumed = index;
            return true;
        }
    }
    *consumed = index;
    return false;
}

/* ---- Transmit --------------------------------------------------------------- */

enum { MIN_PULSE_TICKS = 64u, MAX_PULSE_TICKS = 160u };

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
