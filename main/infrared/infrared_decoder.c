#include "infrared_decoder.h"
#include "infrared.h"
#include <string.h>

enum {
    Q_SCALE = 65536,            /* 1.0 normalized trip charge (VDD -> V_trip) */
    R_SCALE = 16777216,         /* Q_SCALE * 256: normalized rate (1/cycle) */
    TRAIL_CYCLES = 4,
    NOMINAL_BIT_CYCLES = 2083,
    MINIMUM_BIT_CYCLES = 2050,  /* -1.6% baud skew */
    MAXIMUM_BIT_CYCLES = 2117,  /* +1.6% baud skew */
    LOOKAHEAD_BLOCK_CYCLES = 2083,
    NOMINAL_INPUT_VARIATION = 4,
    MAX_STRETCHED_PULSE_CYCLES = 1450,
    ACQUIRE_MIN_SAMPLES = 4,
    ACQUIRE_MIN_CYCLES = 1200,
    ACQUIRE_DIP_SNAP_CYCLES = 2400,
    FAST_NOISE_WINDOWS = 4,
    LIVE_NOISE_WINDOWS = 16,
    LIVE_NOISE_MIN_CYCLES = 600000, /* >= 2.5 ms wall-clock spans >= 2.5x 1 kHz PWM & PFM bursts */
    MIN_R_PD = R_SCALE / 1800,  /* slowest physical pad (T_PD <= 1800 cyc) */
    MAX_R_PD = R_SCALE / 20,    /* fastest physical pad (T_PD >= 20 cyc) */
    MIN_PULSE_TICKS = 64u,      /* 0.80 us min electrical width for deep close-range 940nm stretch rescue */
    MAX_PULSE_TICKS = 160u      /* 2.00 us max electrical width */
};

static inline bool earlier(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static inline bool later(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

static inline unsigned popcount16(uint16_t mask)
{
    unsigned count = 0;
    while (mask) {
        mask &= (uint16_t)(mask - 1u);
        ++count;
    }
    return count;
}

static inline int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void sort_i32(int32_t *a, unsigned n)
{
    for (unsigned i = 1u; i < n; ++i) {
        int32_t key = a[i];
        unsigned j = i;
        while (j > 0 && a[j - 1u] > key) {
            a[j] = a[j - 1u];
            --j;
        }
        a[j] = key;
    }
}

void infrared_decoder_init(InfraredDecoder *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
    decoder->jitter_allowance_q8 = NOMINAL_INPUT_VARIATION * 256u;
    decoder->quiet_window_valid = true;
}

void infrared_decoder_set_pad_probe(InfraredDecoder *decoder, uint32_t floating_blocks,
                                    uint16_t probe_dur, uint16_t probe_flt)
{
    decoder->direct_pulled = (floating_blocks == 0u);
    decoder->probe_dur = probe_dur;
    decoder->probe_flt = probe_flt;
}

static void INFRARED_FAST_CODE reset_for_reacquire(InfraredDecoder *decoder);

void infrared_decoder_set_window(InfraredDecoder *decoder, uint32_t floating_blocks)
{
    bool next_direct = (floating_blocks == 0u);
    if (next_direct != decoder->direct_pulled) {
        decoder->direct_pulled = next_direct;
        reset_for_reacquire(decoder);
    }
}

/* Convert one raw hardware observation into exact normalized optical charge
 * and photocurrent rate bounds [r_lo, r_dark], invariant to floating_blocks,
 * bus stalls, and floating<->pulled transitions.
 *   - r_lo:   rate at d_hi (measured end timestamp; lower bound on true rate)
 *   - r_dark: rate at d_hi - gap/2 for normal polls (gap <= 4) so r_bg centers
 *             in the 3-cycle polling box without +3-cycle bias, and at d_hi - gap
 *             for stalled or deadzone polls (gap > 4) so stalls never drag r_bg down. */
typedef struct {
    int32_t d_hi;
    int32_t q_lo;
    int32_t r_lo;
    int32_t r_dark;
    int32_t r_hi;
    bool crossed_floating;
    bool deadzone;
} ObsMetrics;

/* Fast exact 32-bit hardware division for (num * 256) / den (caller guarantees
 * |num| < (1 << 23), covering [-128 * Q_SCALE, +128 * Q_SCALE]; multiplies by
 * 256 instead of left-shifting negative signed integers to avoid C11 UB). */
/* Exact R_SCALE / d lookup for d = 1..511 (2 KB in Flash .rodata, D-cache
 * resident): replaces 3 hardware divisions per floating daylight observation
 * with 1-cycle loads. */
static const uint32_t R_SCALE_DIV[512] = {
    0u, 16777216u, 8388608u, 5592405u, 4194304u, 3355443u, 2796202u, 2396745u,
    2097152u, 1864135u, 1677721u, 1525201u, 1398101u, 1290555u, 1198372u, 1118481u,
    1048576u, 986895u, 932067u, 883011u, 838860u, 798915u, 762600u, 729444u,
    699050u, 671088u, 645277u, 621378u, 599186u, 578524u, 559240u, 541200u,
    524288u, 508400u, 493447u, 479349u, 466033u, 453438u, 441505u, 430185u,
    419430u, 409200u, 399457u, 390167u, 381300u, 372827u, 364722u, 356962u,
    349525u, 342392u, 335544u, 328965u, 322638u, 316551u, 310689u, 305040u,
    299593u, 294337u, 289262u, 284359u, 279620u, 275036u, 270600u, 266305u,
    262144u, 258111u, 254200u, 250406u, 246723u, 243148u, 239674u, 236298u,
    233016u, 229824u, 226719u, 223696u, 220752u, 217885u, 215092u, 212369u,
    209715u, 207126u, 204600u, 202135u, 199728u, 197379u, 195083u, 192841u,
    190650u, 188508u, 186413u, 184365u, 182361u, 180400u, 178481u, 176602u,
    174762u, 172960u, 171196u, 169466u, 167772u, 166111u, 164482u, 162885u,
    161319u, 159783u, 158275u, 156796u, 155344u, 153919u, 152520u, 151146u,
    149796u, 148470u, 147168u, 145888u, 144631u, 143395u, 142179u, 140985u,
    139810u, 138654u, 137518u, 136400u, 135300u, 134217u, 133152u, 132104u,
    131072u, 130055u, 129055u, 128070u, 127100u, 126144u, 125203u, 124275u,
    123361u, 122461u, 121574u, 120699u, 119837u, 118987u, 118149u, 117323u,
    116508u, 115704u, 114912u, 114130u, 113359u, 112598u, 111848u, 111107u,
    110376u, 109655u, 108942u, 108240u, 107546u, 106861u, 106184u, 105517u,
    104857u, 104206u, 103563u, 102927u, 102300u, 101680u, 101067u, 100462u,
    99864u, 99273u, 98689u, 98112u, 97541u, 96978u, 96420u, 95869u,
    95325u, 94786u, 94254u, 93727u, 93206u, 92691u, 92182u, 91678u,
    91180u, 90687u, 90200u, 89717u, 89240u, 88768u, 88301u, 87838u,
    87381u, 86928u, 86480u, 86037u, 85598u, 85163u, 84733u, 84307u,
    83886u, 83468u, 83055u, 82646u, 82241u, 81840u, 81442u, 81049u,
    80659u, 80273u, 79891u, 79512u, 79137u, 78766u, 78398u, 78033u,
    77672u, 77314u, 76959u, 76608u, 76260u, 75915u, 75573u, 75234u,
    74898u, 74565u, 74235u, 73908u, 73584u, 73262u, 72944u, 72628u,
    72315u, 72005u, 71697u, 71392u, 71089u, 70789u, 70492u, 70197u,
    69905u, 69615u, 69327u, 69042u, 68759u, 68478u, 68200u, 67923u,
    67650u, 67378u, 67108u, 66841u, 66576u, 66313u, 66052u, 65793u,
    65536u, 65280u, 65027u, 64776u, 64527u, 64280u, 64035u, 63791u,
    63550u, 63310u, 63072u, 62836u, 62601u, 62368u, 62137u, 61908u,
    61680u, 61455u, 61230u, 61008u, 60787u, 60567u, 60349u, 60133u,
    59918u, 59705u, 59493u, 59283u, 59074u, 58867u, 58661u, 58457u,
    58254u, 58052u, 57852u, 57653u, 57456u, 57260u, 57065u, 56871u,
    56679u, 56488u, 56299u, 56111u, 55924u, 55738u, 55553u, 55370u,
    55188u, 55007u, 54827u, 54648u, 54471u, 54295u, 54120u, 53946u,
    53773u, 53601u, 53430u, 53261u, 53092u, 52924u, 52758u, 52593u,
    52428u, 52265u, 52103u, 51941u, 51781u, 51622u, 51463u, 51306u,
    51150u, 50994u, 50840u, 50686u, 50533u, 50382u, 50231u, 50081u,
    49932u, 49784u, 49636u, 49490u, 49344u, 49200u, 49056u, 48913u,
    48770u, 48629u, 48489u, 48349u, 48210u, 48072u, 47934u, 47798u,
    47662u, 47527u, 47393u, 47259u, 47127u, 46995u, 46863u, 46733u,
    46603u, 46474u, 46345u, 46218u, 46091u, 45964u, 45839u, 45714u,
    45590u, 45466u, 45343u, 45221u, 45100u, 44979u, 44858u, 44739u,
    44620u, 44501u, 44384u, 44267u, 44150u, 44034u, 43919u, 43804u,
    43690u, 43577u, 43464u, 43351u, 43240u, 43129u, 43018u, 42908u,
    42799u, 42690u, 42581u, 42473u, 42366u, 42259u, 42153u, 42048u,
    41943u, 41838u, 41734u, 41630u, 41527u, 41425u, 41323u, 41221u,
    41120u, 41020u, 40920u, 40820u, 40721u, 40622u, 40524u, 40427u,
    40329u, 40233u, 40136u, 40041u, 39945u, 39850u, 39756u, 39662u,
    39568u, 39475u, 39383u, 39290u, 39199u, 39107u, 39016u, 38926u,
    38836u, 38746u, 38657u, 38568u, 38479u, 38391u, 38304u, 38216u,
    38130u, 38043u, 37957u, 37871u, 37786u, 37701u, 37617u, 37532u,
    37449u, 37365u, 37282u, 37200u, 37117u, 37035u, 36954u, 36873u,
    36792u, 36711u, 36631u, 36551u, 36472u, 36393u, 36314u, 36235u,
    36157u, 36080u, 36002u, 35925u, 35848u, 35772u, 35696u, 35620u,
    35544u, 35469u, 35394u, 35320u, 35246u, 35172u, 35098u, 35025u,
    34952u, 34879u, 34807u, 34735u, 34663u, 34592u, 34521u, 34450u,
    34379u, 34309u, 34239u, 34169u, 34100u, 34030u, 33961u, 33893u,
    33825u, 33756u, 33689u, 33621u, 33554u, 33487u, 33420u, 33354u,
    33288u, 33222u, 33156u, 33091u, 33026u, 32961u, 32896u, 32832u,
};

static inline __attribute__((always_inline)) int32_t r_scale_div(int32_t d)
{
    if (__builtin_expect((uint32_t)d < 512u, 1)) {
        return (int32_t)R_SCALE_DIV[(uint32_t)d];
    }
    return R_SCALE / d;
}

static inline __attribute__((always_inline)) int32_t div_shl8(int32_t num, int32_t den)
{
    return (num * 256) / den;
}

static inline __attribute__((always_inline)) int32_t mul_shr8(int32_t a, int32_t b)
{
    if (__builtin_expect(a > -(1 << 20) && a < (1 << 20) && b >= 0 && b < 2048, 1)) {
        return (a * b) >> 8;
    }
    return (int32_t)(((int64_t)a * b) >> 8);
}

static inline __attribute__((always_inline)) ObsMetrics
obs_to_charge_rate(const InfraredDecoder *decoder, const InfraredObservation *obs)
{
    int32_t d_hi = (int32_t)obs->duration - TRAIL_CYCLES;
    if (d_hi < 8) d_hi = 8;
    int32_t gap = (int32_t)obs->sample_gap_cycles;
    if (gap < 2) gap = 2;
    int32_t d_lo = d_hi - gap;
    if (d_lo < 4) d_lo = 4;
    int32_t dark_sub = gap <= 4 ? (gap >> 1) : gap;
    int32_t d_dark = d_hi - dark_sub;
    if (d_dark < 4) d_dark = 4;

    bool crossed_floating = (!decoder->direct_pulled && obs->floating_cycles == 0u);
    if (crossed_floating) {
        int32_t r_lo = r_scale_div(d_hi);
        int32_t r_dark = (d_dark == d_hi) ? r_lo : r_scale_div(d_dark);
        int32_t r_hi = (d_lo == d_dark) ? r_dark : r_scale_div(d_lo);
        return (ObsMetrics){
            .d_hi = d_hi,
            .q_lo = Q_SCALE,
            .r_lo = r_lo,
            .r_dark = r_dark,
            .r_hi = r_hi,
            .crossed_floating = true,
            .deadzone = false
        };
    }

    int32_t p_hi;
    int32_t p_lo;
    int32_t p_dark;
    if (decoder->direct_pulled) {
        p_hi = d_hi;
        p_lo = d_lo;
        p_dark = d_dark;
    } else {
        int32_t f = (int32_t)obs->floating_cycles;
        p_hi = d_hi > f ? d_hi - f : 0;
        p_lo = p_hi > gap ? p_hi - gap : 0;
        p_dark = p_hi > dark_sub ? p_hi - dark_sub : 0;
    }
    /* First-pulled-poll deadzone crossing: pin was still high at the last
     * floating poll (d_lo, p_lo == 0) and already low on the very first pulled
     * poll (d_hi = f + 4). d_lo = d_hi - gap cancels pull-enable bus stalls. */
    bool deadzone = (!decoder->direct_pulled && p_lo == 0);

    int32_t r_pd = decoder->r_pd;
    int32_t q_lo, q_dark, q_hi;
    if (__builtin_expect((uint32_t)p_hi < 2048u, 1)) {
        uint32_t rpu = (uint32_t)r_pd;
        q_lo = Q_SCALE - (int32_t)((rpu * (uint32_t)p_hi) >> 8);
        q_dark = Q_SCALE - (int32_t)((rpu * (uint32_t)p_dark) >> 8);
        q_hi = Q_SCALE - (int32_t)((rpu * (uint32_t)p_lo) >> 8);
    } else {
        q_lo = Q_SCALE - (int32_t)(((int64_t)r_pd * p_hi) >> 8);
        q_dark = Q_SCALE - (int32_t)(((int64_t)r_pd * p_dark) >> 8);
        q_hi = Q_SCALE - (int32_t)(((int64_t)r_pd * p_lo) >> 8);
    }
    if (q_lo < -(1 << 22)) q_lo = -(1 << 22);
    if (q_dark < -(1 << 22)) q_dark = -(1 << 22);
    if (q_hi < -(1 << 22)) q_hi = -(1 << 22);
    int32_t r_lo = div_shl8(q_lo, d_hi);
    int32_t r_dark = (d_dark == d_hi && q_dark == q_lo) ? r_lo : div_shl8(q_dark, d_dark);
    int32_t r_hi = (d_lo == d_dark && q_hi == q_dark) ? r_dark : div_shl8(q_hi, d_lo);
    if (r_dark < r_lo) r_dark = r_lo;
    if (r_hi < r_dark) r_hi = r_dark;

    return (ObsMetrics){
        .d_hi = d_hi,
        .q_lo = q_lo,
        .r_lo = r_lo,
        .r_dark = r_dark,
        .r_hi = r_hi,
        .crossed_floating = false,
        .deadzone = deadzone
    };
}

static inline __attribute__((always_inline)) int32_t
delayed_d_hi(const InfraredDelayedObservation *s)
{
    int32_t d = (int32_t)s->duration - TRAIL_CYCLES;
    return d > 8 ? d : 8;
}

static inline __attribute__((always_inline)) int32_t
crossing_rate(const InfraredDecoder *decoder, bool crossed_floating)
{
    int32_t r_amb = decoder->r_bg > 0 ? decoder->r_bg : 0;
    int32_t r_cross = crossed_floating ? r_amb : (decoder->r_pd + r_amb);
    if (r_cross < R_SCALE / 2000) r_cross = R_SCALE / 2000;
    return r_cross;
}

static inline void set_noise_d_ref(InfraredDecoder *decoder, uint16_t d_ref)
{
    decoder->noise_d_ref = d_ref;
    decoder->noise_d_inv_q16 = d_ref ? ((1u << 16) + (uint32_t)d_ref / 2u) / (uint32_t)d_ref : 0u;
}

static inline __attribute__((always_inline)) int32_t
charge_threshold(const InfraredDecoder *decoder, int32_t d_hi,
                 bool crossed_floating, bool start_bit)
{
    int32_t r_cross = crossing_rate(decoder, crossed_floating);
    /* r_bg tracks the symmetric midpoint of any PWM wave ([r_off, r_off + r_i]),
     * so quiet PWM-ON peaks sit at +0.5*r_i above r_bg. Adding 0.625*r_i covers
     * asymmetric duty (20..80%) and 120 Hz slope lag; during an un-converged
     * pulled->floating jump, add +0.125*r_i (total 0.75*r_i) for the ~1.25x
     * linear-RC Jacobian until fast_noise_pending measures true floating r_i. */
    int32_t r_eff_i = (decoder->r_i_allow >> 1) + (decoder->r_i_allow >> 3) + decoder->r_i_guard;
    if (crossed_floating && !decoder->cal_floating &&
        decoder->noise_d_ref == decoder->cal_d_ref) {
        r_eff_i += (decoder->r_i_allow >> 3);
    }
    /* Extreme-value headroom on voltage/PFM noise (1.25x covers 3.5-sigma tails
     * across 10k+ samples). On a pulled pad whose ambient rose before live noise
     * commits (quiet_d_est < noise_d_ref), faster crossing slope (I_pd(V_trip)+I_amb)
     * reduces apparent voltage-noise charge proportionally to quiet_d_est / noise_d_ref
     * (clamped >= 0.75x; automatically 1.0x once live_noise updates noise_d_ref). */
    int32_t q_v_base = decoder->q_v_allow;
    if (!crossed_floating && !decoder->cal_floating && q_v_base > 0 &&
        decoder->quiet_d_est > 0u && decoder->quiet_d_est < decoder->noise_d_ref) {
        uint32_t ratio_q12 = ((uint32_t)decoder->quiet_d_est * decoder->noise_d_inv_q16) >> 4;
        int32_t scaled = (int32_t)(((uint32_t)q_v_base * ratio_q12) >> 12);
        int32_t floor_qv = (q_v_base * 3) >> 2;
        q_v_base = scaled > floor_qv ? scaled : floor_qv;
    }
    /* q_nom is sized for a 3-cycle poll box; on a pulled 2-cycle dedicated-GPIO
     * loop (min_gap == 2), analyze_quiet_window() only subtracts 2 cycles into
     * r_hi, so half a cycle (r_cross >> 9) of poll-box quantization spills into
     * q_v_allow and would be double-counted on top of q_nom. Leave floating
     * (bright/daylight) thresholds untouched so saturation-tail & 120 Hz flicker
     * noise margin stays full. */
    if (!crossed_floating && decoder->min_gap == 2u && q_v_base > 0) {
        int32_t q_gap_overlap = r_cross >> 9;
        q_v_base = q_v_base > q_gap_overlap ? (q_v_base - q_gap_overlap) : 0;
    }
    int32_t q_v_eff = q_v_base + (q_v_base >> 2);
    int32_t q_noise = q_v_eff + (r_eff_i ? mul_shr8(r_eff_i, d_hi) : 0);
    int32_t nom_q8 = start_bit ? (NOMINAL_INPUT_VARIATION * 240) : (NOMINAL_INPUT_VARIATION * 208);
    int32_t q_nom = __builtin_expect((uint32_t)r_cross < (1u << 21), 1)
        ? (int32_t)(((uint32_t)nom_q8 * (uint32_t)r_cross) >> 16)
        : (int32_t)(((int64_t)nom_q8 * r_cross) >> 16);
    int32_t thresh = q_noise + q_nom;
    if (thresh < 256) thresh = 256;
    if (thresh > Q_SCALE) thresh = Q_SCALE;
    return thresh;
}

static void sync_telemetry_fields(InfraredDecoder *decoder, int32_t d_hi, bool crossed_floating)
{
    int32_t r_cross = crossing_rate(decoder, crossed_floating);
    int32_t thresh = charge_threshold(decoder, d_hi, crossed_floating, true);
    uint32_t rc_half = (uint32_t)r_cross >> 1;
    uint32_t allow_q8 = rc_half > 0u ? (((uint32_t)thresh << 15) / rc_half) : 65535u;
    if (allow_q8 < NOMINAL_INPUT_VARIATION * 256u) allow_q8 = NOMINAL_INPUT_VARIATION * 256u;
    if (allow_q8 > 65535u) allow_q8 = 65535u;
    decoder->jitter_allowance_q8 = allow_q8;

    uint32_t r_amb = decoder->r_bg > 0 ? (uint32_t)decoder->r_bg : 0u;
    uint32_t denom = r_amb + (uint32_t)decoder->r_pd;
    uint32_t d4 = denom >> 4;
    decoder->floating_compensation_q8 = d4 > 0u
        ? (uint32_t)clamp_i32((int32_t)(((r_amb << 4) + (d4 >> 1)) / d4), 0, 256)
        : 0u;
    int32_t bg_cyc = d_hi + TRAIL_CYCLES;
    if (bg_cyc > 0) {
        decoder->background_q8 = (uint32_t)bg_cyc << 8;
    }
}

typedef struct {
    int32_t q_span;
    int32_t r_i;
    int32_t r_med;
    int32_t r_bot;
    int32_t r_top;
    int32_t d_avg;
    int64_t var_x;
    int64_t cov1;
    int64_t cov2;
    int8_t step_dir; /* +1 single rising step, -1 single falling step, 0 stationary/oscillatory */
    bool valid;
} QuietWindowMetrics;

/* Branchless 19-comparator sorting network for 8-element median (maps directly
 * to Xtensa LX7 hardware min/max instructions with zero loops or calls). */
#define CSWAP(a, b) do { int32_t _lo = (a) < (b) ? (a) : (b); int32_t _hi = (a) < (b) ? (b) : (a); (a) = _lo; (b) = _hi; } while (0)
static inline int32_t median8(const int32_t *src)
{
    int32_t x0 = src[0], x1 = src[1], x2 = src[2], x3 = src[3];
    int32_t x4 = src[4], x5 = src[5], x6 = src[6], x7 = src[7];
    CSWAP(x0, x1); CSWAP(x2, x3); CSWAP(x4, x5); CSWAP(x6, x7);
    CSWAP(x0, x2); CSWAP(x1, x3); CSWAP(x4, x6); CSWAP(x5, x7);
    CSWAP(x1, x2); CSWAP(x5, x6);
    CSWAP(x0, x4); CSWAP(x1, x5); CSWAP(x2, x6); CSWAP(x3, x7);
    CSWAP(x2, x4); CSWAP(x3, x5);
    CSWAP(x1, x2); CSWAP(x3, x4); CSWAP(x5, x6);
    return (x3 + x4) / 2;
}
#undef CSWAP

static QuietWindowMetrics __attribute__((noinline)) INFRARED_FAST_CODE
analyze_quiet_window(const InfraredDecoder *decoder,
                     const int32_t d[64], const int32_t q_lo[64],
                     const int32_t r_lo[64], const int32_t r_dark[64],
                     const int32_t r_hi[64])
{
    /* Detect smooth 100/120 Hz flicker ramps and curved half-wave knees using
     * 8-sample octile medians (immune to single-sample 40 mV PFM spikes!).
     * A square-wave PWM edge puts >= 75% of the total span into 1 octile step
     * (failing max_oct * 3 <= aspan), whereas a smooth 100/120 Hz ramp spreads
     * evenly across >= 4 octiles (~14-25% per octile step). */
    int32_t r_mid[64];
    for (unsigned k = 0; k < 64u; ++k) {
        r_mid[k] = (r_lo[k] + r_dark[k]) >> 1;
    }
    int32_t oct[8];
    for (unsigned m = 0; m < 8u; ++m) {
        oct[m] = median8(r_mid + m * 8u);
    }
    int32_t q0 = (oct[0] + oct[1]) / 2;
    int32_t q1 = (oct[2] + oct[3]) / 2;
    int32_t q2 = (oct[4] + oct[5]) / 2;
    int32_t q3 = (oct[6] + oct[7]) / 2;
    int32_t s0 = q1 - q0, s1 = q2 - q1, s2 = q3 - q2;
    int32_t ramp_span = 0;
    bool pos_mono = (s0 >= 0 && s1 >= 0 && s2 >= 0) &&
                    ((s0 > 0) + (s1 > 0) + (s2 > 0) >= 2);
    bool neg_mono = (s0 <= 0 && s1 <= 0 && s2 <= 0) &&
                    ((s0 < 0) + (s1 < 0) + (s2 < 0) >= 2);
    if (pos_mono || neg_mono) {
        int32_t span = q3 - q0;
        int32_t aspan = span < 0 ? -span : span;
        int32_t max_oct = 0;
        for (unsigned m = 0; m < 7u; ++m) {
            int32_t ds = oct[m + 1u] - oct[m];
            if (ds < 0) ds = -ds;
            if (ds > max_oct) max_oct = ds;
        }
        if (aspan > 0 && max_oct * 3 <= aspan) {
            ramp_span = span; /* spans 48 samples (idx 7.5 -> 55.5) */
        }
    }

    int32_t r_min_hi = INT32_MAX;
    int32_t r_min_dark = INT32_MAX;
    int32_t top6[6];
    int32_t bot6[6];
    int32_t d_sum = 0;
    int64_t r_sum = 0;
    int64_t dt_r_sum = 0;
    int32_t dt_q_buf[64];
    int32_t dt_rmid_buf[64];
    const int32_t *dt_q = q_lo;
    const int32_t *dt_rmid = r_mid;

    for (unsigned i = 0; i < 6u; ++i) {
        top6[i] = INT32_MIN;
        bot6[i] = INT32_MAX;
    }
    int32_t dt_min = INT32_MAX;
    int32_t dt_max = INT32_MIN;
    if (ramp_span == 0) {
        for (unsigned k = 0; k < 64u; ++k) {
            int32_t rl = r_lo[k];
            int32_t rd = r_dark[k];
            int32_t rh = r_hi[k];
            int32_t rm = r_mid[k];
            if (rh < r_min_hi) r_min_hi = rh;
            if (rd < r_min_dark) r_min_dark = rd;
            if (rm < dt_min) dt_min = rm;
            if (rm > dt_max) dt_max = rm;
            d_sum += d[k];
            r_sum += rm;
            if (rl > top6[5]) {
                unsigned j = 5u;
                while (j > 0 && top6[j - 1u] < rl) {
                    top6[j] = top6[j - 1u];
                    --j;
                }
                top6[j] = rl;
            }
            if (rh < bot6[5]) {
                unsigned j = 5u;
                while (j > 0 && bot6[j - 1u] > rh) {
                    bot6[j] = bot6[j - 1u];
                    --j;
                }
                bot6[j] = rh;
            }
        }
        dt_r_sum = r_sum;
    } else {
        dt_q = dt_q_buf;
        dt_rmid = dt_rmid_buf;
        for (unsigned k = 0; k < 64u; ++k) {
            int32_t dk = (int32_t)k - 31;
            int32_t trend = (__builtin_expect(ramp_span > -(1 << 25) && ramp_span < (1 << 25), 1))
                ? (ramp_span * dk) / 48
                : (int32_t)(((int64_t)ramp_span * dk) / 48);
            int32_t rl = r_lo[k] - trend;
            int32_t rd = r_dark[k] - trend;
            int32_t rh = r_hi[k] - trend;
            int32_t rm = r_mid[k] - trend;
            dt_q_buf[k] = q_lo[k] - mul_shr8(trend, d[k]);
            dt_rmid_buf[k] = rm;

            if (rh < r_min_hi) r_min_hi = rh;
            if (rd < r_min_dark) r_min_dark = rd;
            if (rm < dt_min) dt_min = rm;
            if (rm > dt_max) dt_max = rm;
            d_sum += d[k];
            r_sum += r_mid[k];
            dt_r_sum += rm;

            if (rl > top6[5]) {
                unsigned j = 5u;
                while (j > 0 && top6[j - 1u] < rl) {
                    top6[j] = top6[j - 1u];
                    --j;
                }
                top6[j] = rl;
            }
            if (rh < bot6[5]) {
                unsigned j = 5u;
                while (j > 0 && bot6[j - 1u] > rh) {
                    bot6[j] = bot6[j - 1u];
                    --j;
                }
                bot6[j] = rh;
            }
        }
    }

    int32_t dt_mean = (int32_t)(dt_r_sum / 64);
    int64_t var_x = 0, cov1 = 0, cov2 = 0;
    if (__builtin_expect((uint32_t)(dt_max - dt_min) < 65536u, 1)) {
        /* |dt_rmid[k] - dt_mean| < 65536 -> |x| < 4096 -> 64*x^2 < 2^30 < INT32_MAX */
        int32_t v32 = 0, c1_32 = 0, c2_32 = 0;
        int32_t prev_x = 0, prev2_x = 0;
        for (unsigned k = 0; k < 64u; ++k) {
            int32_t x = (dt_rmid[k] - dt_mean) >> 4;
            v32 += x * x;
            if (k > 0u) c1_32 += prev_x * x;
            if (k > 1u) c2_32 += prev2_x * x;
            prev2_x = prev_x;
            prev_x = x;
        }
        var_x = v32;
        cov1 = c1_32;
        cov2 = c2_32;
    } else {
        int32_t prev_x = 0, prev2_x = 0;
        for (unsigned k = 0; k < 64u; ++k) {
            int32_t x = (dt_rmid[k] - dt_mean) >> 4;
            var_x += (int64_t)x * x;
            if (k > 0u) cov1 += (int64_t)prev_x * x;
            if (k > 1u) cov2 += (int64_t)prev2_x * x;
            prev2_x = prev_x;
            prev_x = x;
        }
    }

    int32_t q_span = 0;
    (void)decoder;
    for (unsigned k = 0; k < 64u; ++k) {
        int32_t ex = dt_q[k] - mul_shr8(r_min_hi, d[k]);
        if (ex > q_span) q_span = ex;
    }

    int32_t d_avg = (int32_t)(d_sum / 64);
    if (d_avg < 8) d_avg = 8;
    int32_t r_i = top6[5] > bot6[5] ? top6[5] - bot6[5] : 0;

    /* Distinguish single monotonic step transitions (e.g. Face ID 600 us flood
     * turn-off, hand shadow, or walking out of sunlight) from oscillatory
     * periodic interference (PWM / CFL ballast) by counting hysteretic crossings
     * across the midpoint: a single step crosses once in one direction and shifts
     * q3 - q0 by >= r_i/2, whereas periodic waves oscillate across both edges. */
    int8_t step_dir = 0;
    if (r_i > 0 && (((int64_t)r_i * d_avg) >> 8) >= Q_SCALE / 16) {
        int32_t mid_lvl = bot6[5] + (r_i >> 1);
        int32_t hyst = r_i >> 2;
        int32_t lo_lvl = mid_lvl - hyst;
        int32_t hi_lvl = mid_lvl + hyst;
        int8_t state = 0;
        unsigned up_edges = 0, down_edges = 0;
        for (unsigned k = 0; k < 64u; ++k) {
            if (dt_rmid[k] <= lo_lvl) {
                if (state > 0) down_edges++;
                state = -1;
            } else if (dt_rmid[k] >= hi_lvl) {
                if (state < 0) up_edges++;
                state = 1;
            }
        }
        if (up_edges + down_edges == 1u) {
            int32_t delta = q3 - q0;
            if (up_edges == 1u && delta >= (r_i >> 1)) {
                step_dir = 1;
            } else if (down_edges == 1u && -delta >= (r_i >> 1)) {
                step_dir = -1;
            }
        }
    }

    return (QuietWindowMetrics){
        .q_span = q_span,
        .r_i = r_i,
        .r_med = (int32_t)(r_sum / 64),
        .r_bot = bot6[5],
        .r_top = top6[5],
        .d_avg = d_avg,
        .var_x = var_x,
        .cov1 = cov1,
        .cov2 = cov2,
        .step_dir = step_dir,
        .valid = true
    };
}

static int32_t detect_step_pwm_ri(const int32_t *r_med, unsigned nw)
{
    if (nw < 8u) return 0;
    int32_t diff[64];
    int32_t sharp[64];
    unsigned na = nw - 1u;
    if (na > 63u) na = 63u;
    for (unsigned i = 0; i < na; ++i) {
        diff[i] = r_med[i + 1u] - r_med[i];
    }
    /* Isolate discontinuous 500 Hz..2 kHz PWM edges (monotonic runs <= 3 windows)
     * from smooth 100/120 Hz flicker arches (including half-wave rectified arches,
     * which span >= 5 consecutive same-sign windows). */
    int32_t min_edge = R_SCALE / 4000;
    bool in_arch[64];
    for (unsigned i = 0; i < na; ++i) in_arch[i] = false;
    unsigned i = 0;
    while (i < na) {
        if (diff[i] == 0) {
            i++;
            continue;
        }
        bool pos = diff[i] > 0;
        unsigned j = i + 1u;
        while (j < na && ((pos && diff[j] > 0) || (!pos && diff[j] < 0))) {
            j++;
        }
        if (j - i >= 5u) {
            for (unsigned k = i; k < j; ++k) in_arch[k] = true;
        }
        i = j;
    }
    unsigned pos_sharp = 0, neg_sharp = 0;
    for (unsigned k = 0; k < na; ++k) {
        int32_t dk = diff[k];
        int32_t ak = dk < 0 ? -dk : dk;
        sharp[k] = in_arch[k] ? 0 : ak;
        if (!in_arch[k] && ak > min_edge) {
            if (dk > 0) pos_sharp++; else neg_sharp++;
        }
    }
    if (pos_sharp < 2u || neg_sharp < 2u) return 0;
    sort_i32(sharp, na);
    int32_t step90 = sharp[(na * 90u) / 100u];
    int32_t step50 = sharp[na / 2u];
    if (step90 > step50 * 3 + min_edge) {
        return step90;
    }
    return 0;
}

static void calibrate_r_pd(InfraredDecoder *decoder,
                           const InfraredObservation *observations, unsigned count)
{
    int32_t d_samp[64];
    int32_t f_samp[64];
    unsigned ns = 0;
    unsigned flt_pos = 0;
    /* When a 2-point startup probe is present (captured immediately before
     * observations[0]), compare against the FIRST 32 valid samples (~40-100 us
     * later) so 100/120 Hz lighting flicker (< 0.5% drift over 60 us) never
     * corrupts r_pd. Without a probe, sample uniformly across the whole window. */
    if (decoder->probe_dur > 0u) {
        for (unsigned i = 0; i < count && ns < 32u; ++i) {
            if (observations[i].flags || observations[i].duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                continue;
            }
            d_samp[ns] = observations[i].duration;
            f_samp[ns] = observations[i].floating_cycles;
            if (observations[i].floating_cycles > 0u) flt_pos++;
            ns++;
        }
    } else {
        unsigned step = count > 64u ? count / 64u : 1u;
        for (unsigned i = 0; i < count && ns < 64u; i += step) {
            if (observations[i].flags || observations[i].duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                continue;
            }
            d_samp[ns] = observations[i].duration;
            f_samp[ns] = observations[i].floating_cycles;
            if (observations[i].floating_cycles > 0u) flt_pos++;
            ns++;
        }
    }
    if (!ns) {
        decoder->r_pd = R_SCALE / 120;
        return;
    }

    for (unsigned i = 1u; i < ns; ++i) {
        int32_t kd = d_samp[i], kf = f_samp[i];
        unsigned j = i;
        while (j > 0 && d_samp[j - 1u] > kd) {
            d_samp[j] = d_samp[j - 1u];
            f_samp[j] = f_samp[j - 1u];
            --j;
        }
        d_samp[j] = kd;
        f_samp[j] = kf;
    }
    unsigned mid = ns / 2u;
    int32_t d_cal = d_samp[mid] - TRAIL_CYCLES;
    if (d_cal < 16) d_cal = 16;
    int32_t f_cal = f_samp[mid];

    if (flt_pos > 0u) {
        int32_t f_min = INT32_MAX;
        for (unsigned i = 0; i < ns; ++i) {
            if (f_samp[i] > 0 && f_samp[i] < f_min) f_min = f_samp[i];
        }
        if (f_min < INT32_MAX) decoder->floating_minimum = (uint32_t)f_min;
    }

    if (decoder->probe_dur > 0u) {
        int32_t d_probe = (int32_t)decoder->probe_dur - TRAIL_CYCLES;
        if (d_probe < 16) d_probe = 16;
        int32_t f_probe = (int32_t)decoder->probe_flt;

        if (decoder->direct_pulled) {
            decoder->r_pd = clamp_i32(R_SCALE / d_cal, MIN_R_PD, MAX_R_PD);
        } else if (f_probe == 0) {
            /* Direct-pulled probe (f1 = 0, p1 = d_probe) vs settled window
             * (f2 = f_cal if pulled, or d_cal if floating):
             * exact Cramer's rule gives r_pd = Q * (d_cal - d_probe) / (f_eff * d_probe). */
            int32_t f_eff = (flt_pos * 2u >= ns && f_cal > 0) ? f_cal : d_cal;
            if (d_cal > d_probe + 2 && f_eff >= 16) {
                int64_t num = (int64_t)R_SCALE * (d_cal - d_probe);
                int64_t den = (int64_t)f_eff * d_probe;
                int32_t r_pd = (int32_t)((num + den / 2) / den);
                decoder->r_pd = clamp_i32(r_pd, MIN_R_PD, MAX_R_PD);
            } else {
                decoder->r_pd = clamp_i32(R_SCALE / (d_probe * 2), MIN_R_PD, MAX_R_PD);
            }
        } else if (flt_pos * 2u >= ns && f_cal > 0) {
            int32_t p_cal = d_cal > f_cal ? d_cal - f_cal : 0;
            int32_t p_probe = d_probe > f_probe ? d_probe - f_probe : 0;
            int32_t df = f_cal - f_probe;
            int32_t alpha_q8 = 0;
            if (df >= 16) {
                int32_t dp = p_probe - p_cal;
                alpha_q8 = clamp_i32((dp * 256 + df / 2) / df, 0, 240);
            }
            int32_t denom = p_cal + ((alpha_q8 * f_cal) >> 8);
            if (denom < 16) denom = 16;
            int32_t r_pd = (int32_t)(((int64_t)(256 - alpha_q8) * (R_SCALE / 256)) / denom);
            decoder->r_pd = clamp_i32(r_pd, MIN_R_PD, MAX_R_PD);
            decoder->floating_compensation_q8 = (uint32_t)alpha_q8;
        } else {
            if (d_cal > d_probe + 2) {
                int32_t r_pd = R_SCALE / d_probe - R_SCALE / d_cal;
                decoder->r_pd = clamp_i32(r_pd, MIN_R_PD, MAX_R_PD);
            } else {
                decoder->r_pd = clamp_i32(R_SCALE / (d_probe * 2), MIN_R_PD, MAX_R_PD);
            }
        }
        return;
    }

    /* Fallback for legacy pre-recorded fixtures without a 2-point startup probe. */
    if (flt_pos * 2u < ns) {
        decoder->direct_pulled = true;
        decoder->r_pd = clamp_i32(R_SCALE / d_cal, MIN_R_PD, MAX_R_PD);
        return;
    }

    int64_t var = 0, cov = 0;
    for (unsigned i = 1u; i < count; ++i) {
        const InfraredObservation *a = &observations[i - 1u];
        const InfraredObservation *b = &observations[i];
        if (a->flags || b->flags || !a->floating_cycles || !b->floating_cycles ||
            a->duration <= a->floating_cycles || b->duration <= b->floating_cycles ||
            a->duration > INFRARED_MAX_OBSERVATION_CYCLES ||
            b->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
            continue;
        }
        int32_t df = (int32_t)b->floating_cycles - (int32_t)a->floating_cycles;
        if (df == 0 || df > 120 || df < -120) continue;
        int32_t pa = (int32_t)a->duration - (int32_t)a->floating_cycles;
        int32_t pb = (int32_t)b->duration - (int32_t)b->floating_cycles;
        int32_t dp = pb - pa;
        if (dp > 80 || dp < -80) continue;
        var += (int64_t)df * df;
        cov += (int64_t)df * (-dp);
    }
    int32_t alpha_q8 = 0;
    if (var >= 800 && cov > 0) {
        alpha_q8 = clamp_i32((int32_t)((cov * 256) / var), 0, 240);
    }
    int32_t p_cal = d_cal > f_cal ? d_cal - f_cal : 16;
    int32_t denom = p_cal + ((alpha_q8 * f_cal) >> 8);
    if (denom < 16) denom = 16;
    decoder->r_pd = clamp_i32((int32_t)(((int64_t)(256 - alpha_q8) * (R_SCALE / 256)) / denom),
                              MIN_R_PD, MAX_R_PD);
    decoder->floating_compensation_q8 = (uint32_t)alpha_q8;
}

void infrared_decoder_measure_noise(InfraredDecoder *decoder,
                                    const InfraredObservation *observations, unsigned count)
{
    if (!observations || count < 64u) {
        return;
    }
    calibrate_r_pd(decoder, observations, count);

    /* Measure baseline unstalled polling loop gap (e.g. 3 cyc in fast loop,
     * 8 cyc on ESP32-S3 GPIO APB reads) so bus-stall detection is self-calibrating. */
    uint8_t min_g = 255u;
    for (unsigned i = 0; i < count; ++i) {
        if (!observations[i].flags && observations[i].sample_gap_cycles >= 2u &&
            observations[i].sample_gap_cycles < min_g) {
            min_g = observations[i].sample_gap_cycles;
        }
    }
    if (min_g < 255u) {
        decoder->min_gap = min_g;
    }

    int32_t win_qspan[64];
    int32_t win_ri[64];
    int32_t all_qspan[64];
    int32_t win_r_med[64];
    int32_t win_r_bot[64];
    int32_t win_r_top[64];
    int32_t step_ri_vals[64];
    uint32_t win_base[64];
    uint8_t win_narrow_pos[64];
    uint8_t all_narrow_pos[64];
    int32_t tmp[64];
    uint32_t d_sum = 0, all_d_sum = 0;
    int64_t var_sum = 0, cov1_sum = 0, cov2_sum = 0;
    unsigned nw = 0, all_nw = 0, n_step = 0, up_steps = 0, down_steps = 0;

    for (unsigned base = 0; base + 64u <= count && all_nw < 64u; base += 64u) {
        int32_t d[64], q_lo[64], r_lo[64], r_dark[64], r_hi[64];
        bool ok = true;
        for (unsigned k = 0; k < 64u; ++k) {
            const InfraredObservation *o = &observations[base + k];
            if (o->flags || o->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                ok = false;
                break;
            }
            ObsMetrics m = obs_to_charge_rate(decoder, o);
            d[k] = m.d_hi;
            q_lo[k] = m.q_lo;
            r_lo[k] = m.r_lo;
            r_dark[k] = m.r_dark;
            r_hi[k] = m.r_hi;
        }
        if (!ok) continue;
        QuietWindowMetrics w = analyze_quiet_window(decoder, d, q_lo, r_lo, r_dark, r_hi);
        /* Classify sparse, strictly positive-going, narrow (IrDA-width <= 3.2 us or <= 2 samples)
         * external optical bursts so unpaired startup traffic (e.g. 0xFC probes every 1 ms)
         * never blinds calibration, while broadband, PFM, 100/120 Hz flicker, and continuous
         * PWM interference remain fully measured. */
        uint8_t is_narrow_pos = 0u;
        if (w.step_dir == 0 && w.q_span >= Q_SCALE / 20) {
            for (unsigned k = 0; k < 64u; ++k) tmp[k] = r_lo[k];
            sort_i32(tmp, 64u);
            int32_t r_wmed = tmp[32];
            int32_t q_pos = 0, q_neg = 0;
            for (unsigned k = 0; k < 64u; ++k) {
                int32_t res = q_lo[k] - mul_shr8(r_wmed, d[k]);
                if (res > q_pos) q_pos = res;
                if (-res > q_neg) q_neg = -res;
            }
            if (q_pos >= Q_SCALE / 20 && q_pos > q_neg * 3) {
                int32_t half_pos = q_pos >> 1;
                unsigned run_n = 0u, max_run_n = 0u;
                uint32_t run_cyc = 0u, max_run_cyc = 0u;
                for (unsigned k = 0; k < 64u; ++k) {
                    int32_t res = q_lo[k] - mul_shr8(r_wmed, d[k]);
                    if (res > half_pos) {
                        run_n++;
                        run_cyc += (uint32_t)d[k];
                        if (run_n > max_run_n) max_run_n = run_n;
                        if (run_cyc > max_run_cyc) max_run_cyc = run_cyc;
                    } else {
                        run_n = 0u;
                        run_cyc = 0u;
                    }
                }
                if (max_run_n <= 2u || max_run_cyc <= 768u) {
                    is_narrow_pos = 1u;
                }
            }
        }
        win_r_med[all_nw] = w.r_med;
        win_r_bot[all_nw] = w.r_bot;
        win_r_top[all_nw] = w.r_top;
        all_qspan[all_nw] = w.q_span;
        all_narrow_pos[all_nw] = is_narrow_pos;
        all_d_sum += (uint32_t)w.d_avg;
        all_nw++;
        if (w.step_dir != 0) {
            if (w.step_dir > 0) up_steps++; else down_steps++;
            step_ri_vals[n_step++] = w.r_i;
            continue;
        }
        win_qspan[nw] = w.q_span;
        win_ri[nw] = w.r_i;
        win_base[nw] = base;
        win_narrow_pos[nw] = is_narrow_pos;
        d_sum += (uint32_t)w.d_avg;
        var_sum += w.var_x;
        cov1_sum += w.cov1;
        cov2_sum += w.cov2;
        nw++;
    }
    if (!all_nw) {
        return;
    }

    /* Exclude sparse external IrDA bursts (< 44% of windows, strictly positive narrow
     * optical pulses > 3x median + Q_SCALE/20) before computing q_span, r_i, and step_ri. */
    if (nw >= 4u) {
        for (unsigned i = 0; i < nw; ++i) tmp[i] = win_qspan[i];
        sort_i32(tmp, nw);
        int32_t q_med = tmp[nw / 2u];
        int32_t burst_floor = q_med * 3 + Q_SCALE / 20;
        unsigned n_irda = 0u;
        for (unsigned i = 0; i < nw; ++i) {
            if (win_narrow_pos[i] && win_qspan[i] > burst_floor) {
                n_irda++;
            }
        }
        if (n_irda > 0u && n_irda * 9u < nw * 4u) {
            unsigned kept = 0u;
            for (unsigned i = 0; i < nw; ++i) {
                if (win_narrow_pos[i] && win_qspan[i] > burst_floor) {
                    int32_t d[64], q_lo[64], r_lo[64], r_dark[64], r_hi[64];
                    unsigned base = win_base[i];
                    for (unsigned k = 0; k < 64u; ++k) {
                        ObsMetrics m = obs_to_charge_rate(decoder, &observations[base + k]);
                        d[k] = m.d_hi;
                        q_lo[k] = m.q_lo;
                        r_lo[k] = m.r_lo;
                        r_dark[k] = m.r_dark;
                        r_hi[k] = m.r_hi;
                    }
                    QuietWindowMetrics ex = analyze_quiet_window(decoder, d, q_lo, r_lo, r_dark, r_hi);
                    d_sum -= (uint32_t)ex.d_avg;
                    var_sum -= ex.var_x;
                    cov1_sum -= ex.cov1;
                    cov2_sum -= ex.cov2;
                } else {
                    win_qspan[kept] = win_qspan[i];
                    win_ri[kept] = win_ri[i];
                    kept++;
                }
            }
            nw = kept;
            unsigned kept_all = 0u;
            for (unsigned i = 0; i < all_nw; ++i) {
                if (!(all_narrow_pos[i] && all_qspan[i] > burst_floor)) {
                    win_r_med[kept_all] = win_r_med[i];
                    win_r_bot[kept_all] = win_r_bot[i];
                    win_r_top[kept_all] = win_r_top[i];
                    all_qspan[kept_all] = all_qspan[i];
                    kept_all++;
                }
            }
            if (kept_all > 0u) {
                all_nw = kept_all;
            }
        }
    }

    int32_t step_ri = detect_step_pwm_ri(win_r_med, all_nw);
    if (up_steps >= 2u && down_steps >= 2u && n_step > 0u) {
        sort_i32(step_ri_vals, n_step);
        int32_t sr = step_ri_vals[(n_step * 90u) / 100u];
        if (sr > step_ri) step_ri = sr;
    }

    int32_t d_avg;
    int32_t q_span;
    int32_t r_i;
    if (nw > 0u) {
        d_avg = (int32_t)(d_sum / nw);
        if (d_avg < 8) d_avg = 8;
        sort_i32(win_qspan, nw);
        sort_i32(win_ri, nw);
        unsigned idx95 = nw > 3u ? (nw * 95u) / 100u : nw - 1u;
        if (idx95 >= nw) idx95 = nw - 1u;
        if (nw >= 16u && idx95 > nw - 2u) idx95 = nw - 2u;

        q_span = win_qspan[idx95];
        /* Pooled lag-1 & lag-2 autocorrelation across all N = 64*nw samples:
         * for ANY sinusoid up to Nyquist (including 100 kHz CFL at f ~ fs/4 where
         * rho_1 ~ 0 and rho_2 ~ -1), max(|rho_1|, |rho_2|) >= 0.5 >> 0.167,
         * while i.i.d. white Gaussian poll noise has both |rho_1|,|rho_2| << 0.167. */
        int64_t acov1 = cov1_sum < 0 ? -cov1_sum : cov1_sum;
        int64_t acov2 = cov2_sum < 0 ? -cov2_sum : cov2_sum;
        int64_t acov = acov1 > acov2 ? acov1 : acov2;
        bool pooled_corr = var_sum > 0 && acov * 6 >= var_sum;
        r_i = pooled_corr ? win_ri[idx95] : 0;
        if (step_ri > r_i) r_i = step_ri;
    } else {
        d_avg = (int32_t)(all_d_sum / all_nw);
        if (d_avg < 8) d_avg = 8;
        sort_i32(all_qspan, all_nw);
        q_span = all_qspan[(all_nw * 90u) / 100u];
        r_i = step_ri;
    }

    int32_t q_i_part = (int32_t)(((int64_t)r_i * d_avg) >> 8);
    int32_t q_v = q_span > q_i_part ? q_span - q_i_part : 0;

    decoder->q_v_allow = q_v;
    decoder->r_i_allow = r_i;
    decoder->r_i_guard = 0;
    decoder->cal_d_ref = (uint16_t)d_avg;
    set_noise_d_ref(decoder, (uint16_t)d_avg);
    decoder->quiet_d_est = (uint16_t)d_avg;
    decoder->cal_floating = !decoder->direct_pulled && decoder->floating_minimum == 0u;

    sort_i32(win_r_med, all_nw);
    int32_t r_bg0 = win_r_med[all_nw / 2u];
    if (r_i > 0) {
        sort_i32(win_r_bot, all_nw);
        sort_i32(win_r_top, all_nw);
        int32_t r_half = r_i >> 1;
        int32_t lo_mid = win_r_bot[all_nw / 10u] + r_half;
        int32_t hi_mid = win_r_top[all_nw - 1u - all_nw / 10u] - r_half;
        if (r_bg0 < lo_mid) r_bg0 = lo_mid;
        if (r_bg0 > hi_mid && hi_mid >= lo_mid) r_bg0 = hi_mid;
    }
    decoder->r_bg = r_bg0;
    sync_telemetry_fields(decoder, d_avg, !decoder->direct_pulled && decoder->floating_minimum == 0u);
}

static void INFRARED_FAST_CODE reset_framing(InfraredDecoder *decoder)
{
    decoder->receiving_byte = false;
    decoder->hyp_count = 0;
    decoder->byte_saturated = false;
    decoder->recovering = false;
    decoder->recovering_quiet = 0;
    decoder->quiet_ready = false;
    decoder->pulse.active = false;
    decoder->pulse.saturated = false;
    decoder->pulse.peak_r = 0;
    decoder->last_sat_crossing = 0;
    decoder->previous_r_excess = 0;
    decoder->consecutive_lit = 0;
}

static void INFRARED_FAST_CODE reset_quiet_window(InfraredDecoder *decoder)
{
    decoder->quiet_window_samples = 0;
    decoder->quiet_window_valid = true;
}

static void INFRARED_FAST_CODE reset_current_block_stats(InfraredDecoder *decoder)
{
    decoder->cur_min_lo = INT32_MAX;
    decoder->cur_min_hi = INT32_MAX;
    decoder->cur_min2_hi = INT32_MAX;
    decoder->cur_min_clean = INT32_MAX;
    decoder->cur_max_lo = INT32_MIN;
    decoder->cur_max_d = 0;
    decoder->cur_max_d_floating = false;
    decoder->cur_has_sat = false;
}

static void INFRARED_FAST_CODE reset_queues(InfraredDecoder *decoder)
{
    reset_framing(decoder);
    decoder->delayed_head = 0;
    decoder->ready_count = 0;
    decoder->prior_count = 0;
    decoder->current_count = 0;
    decoder->qw_cooldown_active = false;
    reset_current_block_stats(decoder);
    reset_quiet_window(decoder);
}

static void INFRARED_FAST_CODE reset_for_reacquire(InfraredDecoder *decoder)
{
    reset_queues(decoder);
    decoder->background_ready = false;
    decoder->sample_count = 0;
    decoder->acquire_dips = 0;
    decoder->rearm_recovery = 0;
    decoder->non_irda_squelch = false;
    decoder->non_irda_in_mark = false;
    decoder->framing_errors = 0;
    decoder->live_windows = 0;
    decoder->live_up_steps = 0;
    decoder->live_down_steps = 0;
    decoder->live_step_ri = 0;
    decoder->live_cycles = 0;
    decoder->live_var_sum = 0;
    decoder->live_cov1_sum = 0;
    decoder->live_cov2_sum = 0;
    decoder->live_d_sum = 0;
}

void infrared_decoder_rearm(InfraredDecoder *decoder)
{
    reset_queues(decoder);
    decoder->framing_errors = 0;
    decoder->rearm_recovery = 1u;
    decoder->non_irda_squelch = false;
    decoder->non_irda_in_mark = false;
    decoder->live_windows = 0;
    decoder->live_up_steps = 0;
    decoder->live_down_steps = 0;
    decoder->live_step_ri = 0;
    decoder->live_cycles = 0;
    decoder->live_var_sum = 0;
    decoder->live_cov1_sum = 0;
    decoder->live_cov2_sum = 0;
    decoder->live_d_sum = 0;
}

static bool INFRARED_FAST_CODE __attribute__((noinline))
reject(InfraredDecoder *decoder, uint32_t cycle, uint8_t error, InfraredDecodedByte *byte)
{
    if (error == INFRARED_ERROR_FRAMING && decoder->receiving_byte &&
        !decoder->byte_saturated && decoder->zero_bits == 1u) {
        int32_t bump = Q_SCALE / 128;
        if (decoder->q_v_allow < Q_SCALE - bump) {
            decoder->q_v_allow += bump;
        }
    }
    if (error == INFRARED_ERROR_FRAMING && decoder->consecutive_lit < 4u &&
        ++decoder->framing_errors < 2u) {
        reset_framing(decoder);
    } else {
        reset_for_reacquire(decoder);
    }
    byte->completed_cycle = cycle;
    byte->value = 0;
    byte->errors = error;
    return true;
}

static void INFRARED_FAST_CODE commit_live_noise(InfraredDecoder *decoder)
{
    unsigned nw = decoder->live_windows;
    if (!nw) return;

    int32_t qv[INFRARED_NOISE_HIST_CAP];
    int32_t ri[INFRARED_NOISE_HIST_CAP];
    for (unsigned i = 0; i < nw; ++i) {
        qv[i] = decoder->live_q_v[i];
        ri[i] = decoder->live_r_i[i];
    }
    int32_t step_ri = detect_step_pwm_ri(decoder->live_r_med, nw);
    if (decoder->live_up_steps >= 2u && decoder->live_down_steps >= 2u &&
        decoder->live_step_ri > step_ri) {
        step_ri = decoder->live_step_ri;
    }
    sort_i32(qv, nw);
    sort_i32(ri, nw);
    unsigned idx = nw > 2u ? (nw * 90u) / 100u : nw - 1u;
    if (idx >= nw) idx = nw - 1u;

    int32_t q_span = qv[idx];
    int64_t acov1 = decoder->live_cov1_sum < 0 ? -decoder->live_cov1_sum : decoder->live_cov1_sum;
    int64_t acov2 = decoder->live_cov2_sum < 0 ? -decoder->live_cov2_sum : decoder->live_cov2_sum;
    int64_t acov = acov1 > acov2 ? acov1 : acov2;
    bool pooled_corr = decoder->live_var_sum > 0 && acov * 6 >= decoder->live_var_sum;
    int32_t r_i = pooled_corr ? ri[idx] : 0;
    if (step_ri > r_i) r_i = step_ri;
    int32_t d_avg = (int32_t)(decoder->live_d_sum / nw);
    if (d_avg < 8) d_avg = 8;
    int32_t q_i_part = (int32_t)(((int64_t)r_i * d_avg) >> 8);
    int32_t q_v = q_span > q_i_part ? q_span - q_i_part : 0;

    if (decoder->fast_noise_pending) {
        /* Fast regime-shift convergence: absorb newly visible PWM/PFM noise
         * immediately without wiping out startup protection OR resetting the
         * ongoing >= 2.5 ms full measurement accumulator. */
        if (q_v > decoder->q_v_allow) decoder->q_v_allow = q_v;
        if (r_i > decoder->r_i_allow) decoder->r_i_allow = r_i;
        decoder->r_i_guard = 0;
        set_noise_d_ref(decoder, (uint16_t)d_avg);
        decoder->fast_noise_pending = false;
        sync_telemetry_fields(decoder, d_avg, !decoder->direct_pulled && decoder->floating_minimum == 0u);
        return;
    }
    /* Full >= 2.5 ms quiet measurement: raise immediately on new noise, and
     * decay smoothly downward so brief quiet lulls cannot collapse PFM/PWM floors. */
    decoder->q_v_allow = q_v >= decoder->q_v_allow
        ? q_v : (decoder->q_v_allow * 3 + q_v) / 4;
    decoder->r_i_allow = r_i >= decoder->r_i_allow
        ? r_i : (decoder->r_i_allow * 3 + r_i) / 4;
    decoder->r_i_guard = 0;
    set_noise_d_ref(decoder, (uint16_t)d_avg);
    decoder->fast_noise_pending = false;
    decoder->live_windows = 0;
    decoder->live_up_steps = 0;
    decoder->live_down_steps = 0;
    decoder->live_step_ri = 0;
    decoder->live_cycles = 0;
    decoder->live_var_sum = 0;
    decoder->live_cov1_sum = 0;
    decoder->live_cov2_sum = 0;
    decoder->live_d_sum = 0;
    if (d_avg < 160 && decoder->qw_last_cycle) {
        decoder->qw_next_cycle = decoder->qw_last_cycle + 192000u;
        decoder->qw_cooldown_active = true;
    }
    sync_telemetry_fields(decoder, d_avg, !decoder->direct_pulled && decoder->floating_minimum == 0u);
}

static void __attribute__((noinline)) INFRARED_FAST_CODE
finish_quiet_window(InfraredDecoder *decoder)
{
    if (decoder->quiet_window_valid) {
        QuietWindowMetrics w = analyze_quiet_window(decoder, decoder->qw_d, decoder->qw_q_lo,
                                                    decoder->qw_r_lo, decoder->qw_r_dark,
                                                    decoder->qw_r_hi);
        if (w.valid) {
            uint32_t win_cyc = (uint32_t)(w.d_avg + 80) * 64u;
            if (w.step_dir != 0) {
                /* Single step transition (e.g. Face ID 600 us turn-off or hand shadow):
                 * never feed a one-way transition into q_v_allow / r_i_allow; only
                 * count it toward step_ri when both rising and falling steps recur. */
                if (w.step_dir > 0 && decoder->live_up_steps < 255u) decoder->live_up_steps++;
                if (w.step_dir < 0 && decoder->live_down_steps < 255u) decoder->live_down_steps++;
                if (w.r_i > decoder->live_step_ri) decoder->live_step_ri = w.r_i;
                decoder->live_cycles += win_cyc;
                reset_quiet_window(decoder);
                return;
            }
            /* Upward-only fast convergence on large ambient regime shifts OR
             * newly-appearing runtime rail/post-TX noise at constant ambient.
             * Because fast commit is strictly monotonic upward, it can NEVER
             * shrink startup PFM/PWM protection. */
            if (decoder->noise_d_ref &&
                (w.d_avg * 2 > (int32_t)decoder->noise_d_ref * 3 ||
                 w.d_avg * 4 < (int32_t)decoder->noise_d_ref * 3)) {
                decoder->fast_noise_pending = true;
            }
            int64_t w_acov1 = w.cov1 < 0 ? -w.cov1 : w.cov1;
            int64_t w_acov2 = w.cov2 < 0 ? -w.cov2 : w.cov2;
            int64_t w_acov = w_acov1 > w_acov2 ? w_acov1 : w_acov2;
            int32_t w_ri = (w.var_x > 0 && w_acov * 6 >= w.var_x) ? w.r_i : 0;
            int32_t w_qi = (int32_t)(((int64_t)w_ri * w.d_avg) >> 8);
            int32_t w_qv = w.q_span > w_qi ? w.q_span - w_qi : 0;
            /* Fast commit on newly-appearing rail/PFM noise (w_qv) or optical
             * PWM/CFL (w_ri); commit_live_noise() takes the (nw-2) order
             * statistic once FAST_NOISE_WINDOWS=4 windows arrive, rejecting any
             * single-window PFM coincidence while converging quickly on real
             * sustained PFM/PWM shifts. */
            if (w_qv > decoder->q_v_allow + (decoder->q_v_allow >> 2) + 256 ||
                w_ri > decoder->r_i_allow + (decoder->r_i_allow >> 2) + 256) {
                decoder->fast_noise_pending = true;
            }
            if (decoder->live_windows > 0u) {
                unsigned prev_idx = decoder->live_windows < INFRARED_NOISE_HIST_CAP
                    ? decoder->live_windows - 1u : INFRARED_NOISE_HIST_CAP - 1u;
                int32_t prev_q = decoder->live_q_v[prev_idx];
                int32_t pair_qv = w_qv < prev_q ? w_qv : prev_q;
                if (w_qi < w_qv && pair_qv > decoder->q_v_allow) {
                    decoder->q_v_allow = pair_qv;
                }
            }
            decoder->live_cycles += win_cyc;
            decoder->live_var_sum += w.var_x;
            decoder->live_cov1_sum += w.cov1;
            decoder->live_cov2_sum += w.cov2;
            if (decoder->live_windows < INFRARED_NOISE_HIST_CAP) {
                decoder->live_q_v[decoder->live_windows] = w.q_span;
                decoder->live_r_i[decoder->live_windows] = w.r_i;
                decoder->live_r_med[decoder->live_windows] = w.r_med;
                decoder->live_d_sum += (uint32_t)w.d_avg;
                decoder->live_windows++;
            } else {
                /* Keep folding peak noise into the ring while waiting for 2.5 ms wall-clock
                 * span in fast bright daylight (d_avg ~ 80 cyc). Do NOT overwrite live_r_med[],
                 * which must remain strictly contiguous in time for detect_step_pwm_ri()! */
                unsigned slot = (decoder->live_cycles / (win_cyc ? win_cyc : 1u)) &
                                (INFRARED_NOISE_HIST_CAP - 1u);
                if (w.q_span > decoder->live_q_v[slot]) decoder->live_q_v[slot] = w.q_span;
                if (w.r_i > decoder->live_r_i[slot]) decoder->live_r_i[slot] = w.r_i;
            }
            if (decoder->fast_noise_pending) {
                if (decoder->live_windows >= FAST_NOISE_WINDOWS) {
                    commit_live_noise(decoder);
                }
            } else if (decoder->live_windows >= LIVE_NOISE_WINDOWS &&
                       decoder->live_cycles >= LIVE_NOISE_MIN_CYCLES) {
                commit_live_noise(decoder);
            }
            /* Once 16 contiguous windows have been collected in fast daylight
             * (d < 160 cyc), wait out the rest of LIVE_NOISE_MIN_CYCLES in
             * 800 us chunks so CPU0 stays quiet instead of re-analyzing
             * every 66 us while live_r_med[0..15] remains strictly contiguous
             * for detect_step_pwm_ri(). */
            if (!decoder->fast_noise_pending &&
                decoder->live_windows >= LIVE_NOISE_WINDOWS) {
                decoder->qw_next_cycle = decoder->qw_last_cycle + 192000u;
                decoder->qw_cooldown_active = true;
                decoder->live_cycles += 192000u;
            }
        }
    }
    reset_quiet_window(decoder);
}

static inline __attribute__((always_inline)) void
track_quiet_noise(InfraredDecoder *decoder, const InfraredDelayedObservation *item, uint32_t release)
{
    if (__builtin_expect(decoder->rearm_noise_holdoff, 0)) {
        /* After a hardware TX (INFRARED_OBSERVATION_REARM), hold off quiet-noise
         * accumulation for 150 us so our own 940 nm self-echo bulk diffusion tail
         * never collides with a post-TX PFM spike inside window 0 (RX decoding
         * itself remains active from sample 0). */
        if ((int32_t)(release - decoder->rearm_noise_until) < 0) {
            reset_quiet_window(decoder);
            return;
        }
        decoder->rearm_noise_holdoff = false;
    }
    if (decoder->qw_cooldown_active) {
        if (!decoder->fast_noise_pending && (int32_t)(release - decoder->qw_next_cycle) < 0) {
            return;
        }
        decoder->qw_cooldown_active = false;
    }
    /* Require strictly contiguous quiet samples so 100/120 Hz flicker or ambient
     * ramps across inter-byte gaps never masquerade as high-frequency PWM. */
    if (decoder->quiet_window_samples > 0u &&
        (uint32_t)(release - decoder->qw_last_cycle) > 4000u) {
        reset_quiet_window(decoder);
    }
    decoder->qw_last_cycle = item->end_cycle;

    if (item->flags || item->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
        decoder->quiet_window_valid = false;
    } else if (decoder->quiet_window_valid) {
        unsigned idx = decoder->quiet_window_samples;
        decoder->qw_d[idx] = delayed_d_hi(item);
        decoder->qw_q_lo[idx] = item->q_lo;
        decoder->qw_r_lo[idx] = item->r_lo;
        decoder->qw_r_dark[idx] = item->r_dark;
        decoder->qw_r_hi[idx] = item->r_hi;
    }
    if (++decoder->quiet_window_samples < 64u) {
        return;
    }
    finish_quiet_window(decoder);
}

/* Maximum-parsimony selection among well-supported surviving hypotheses:
 * rejects tiny extreme-corner forced-merge slivers (width < 280 AND < max_w/2)
 * so 0xAA on slow pads never picks a 13-cycle merged hypothesis over a 600-cycle
 * true hypothesis, while a real 1-bit split pulse (~580-628 cyc) always qualifies. */
static const InfraredByteHypothesis *INFRARED_FAST_CODE
select_best_hypothesis(const InfraredDecoder *decoder)
{
    uint32_t max_w = 0;
    for (unsigned i = 0; i < decoder->hyp_count; ++i) {
        uint32_t w = decoder->hyps[i].start_latest - decoder->hyps[i].start_earliest;
        if (w > max_w) max_w = w;
    }
    const InfraredByteHypothesis *best = NULL;
    uint32_t best_width = 0;
    unsigned best_bits = UINT32_MAX;
    for (unsigned i = 0; i < decoder->hyp_count; ++i) {
        const InfraredByteHypothesis *h = &decoder->hyps[i];
        uint32_t width = h->start_latest - h->start_earliest;
        if ((width < 280u && width * 2u < max_w) || width * 5u < max_w * 2u) {
            continue;
        }
        unsigned bits = popcount16(h->zero_bits);
        if (!best || bits < best_bits || (bits == best_bits && width > best_width)) {
            best = h;
            best_width = width;
            best_bits = bits;
        }
    }
    return best ? best : &decoder->hyps[0];
}

static void INFRARED_FAST_CODE sync_hypothesis_envelope(InfraredDecoder *decoder)
{
    uint32_t env_earliest = decoder->hyps[0].start_earliest;
    uint32_t env_latest = decoder->hyps[0].start_latest;
    for (unsigned i = 1u; i < decoder->hyp_count; ++i) {
        if (earlier(decoder->hyps[i].start_earliest, env_earliest)) {
            env_earliest = decoder->hyps[i].start_earliest;
        }
        if (later(decoder->hyps[i].start_latest, env_latest)) {
            env_latest = decoder->hyps[i].start_latest;
        }
    }
    decoder->start_earliest = env_earliest;
    decoder->start_latest = env_latest;
    const InfraredByteHypothesis *best = select_best_hypothesis(decoder);
    decoder->start_reference = best->start_earliest +
                               (best->start_latest - best->start_earliest) / 2u;
    decoder->zero_bits = best->zero_bits;
}

static void INFRARED_FAST_CODE
insert_hypothesis(InfraredByteHypothesis *next, unsigned *next_count,
                  uint32_t ne, uint32_t nl, uint32_t first_cross, uint16_t nz, uint8_t bit)
{
    /* Only merge identical (zero_bits, last_bit) hypotheses whose start intervals
     * overlap or nearly touch, keeping distinct slow-pad branches exact. */
    for (unsigned j = 0; j < *next_count; ++j) {
        if (next[j].zero_bits == nz && next[j].last_bit == bit &&
            !later(ne, next[j].start_latest + 64u) &&
            !later(next[j].start_earliest, nl + 64u)) {
            if (earlier(ne, next[j].start_earliest)) next[j].start_earliest = ne;
            if (later(nl, next[j].start_latest)) next[j].start_latest = nl;
            /* Preserve the UNION of merged branches: keep the later first_crossing
             * so merging a tighter earlier branch never kills a valid continuation. */
            if (later(first_cross, next[j].last_bit_first_crossing)) {
                next[j].last_bit_first_crossing = first_cross;
            }
            next[j].last_bit_closed = false;
            return;
        }
    }
    if (*next_count < INFRARED_MAX_HYPOTHESES) {
        next[(*next_count)++] = (InfraredByteHypothesis){
            .start_earliest = ne,
            .start_latest = nl,
            .last_bit_first_crossing = first_cross,
            .zero_bits = nz,
            .last_bit = bit,
            .last_bit_closed = false
        };
        return;
    }
    /* Evict the hypothesis with narrowest surviving start interval (never evict
     * high-bit hypotheses like 0xAA's 9 zero-bits while wide!). */
    unsigned worst = 0;
    uint32_t worst_w = next[0].start_latest - next[0].start_earliest;
    unsigned worst_bits = popcount16(next[0].zero_bits);
    for (unsigned j = 1u; j < INFRARED_MAX_HYPOTHESES; ++j) {
        uint32_t jw = next[j].start_latest - next[j].start_earliest;
        unsigned jb = popcount16(next[j].zero_bits);
        if (jw < worst_w || (jw == worst_w && jb > worst_bits)) {
            worst = j;
            worst_w = jw;
            worst_bits = jb;
        }
    }
    uint32_t cw = nl - ne;
    unsigned cb = popcount16(nz);
    if (cw > worst_w || (cw == worst_w && cb < worst_bits)) {
        next[worst] = (InfraredByteHypothesis){
            .start_earliest = ne,
            .start_latest = nl,
            .last_bit_first_crossing = first_cross,
            .zero_bits = nz,
            .last_bit = bit,
            .last_bit_closed = false
        };
    }
}

/* Direct per-observation interval constraint propagation on the IrDA bit grid:
 * every illuminated observation can either continue an unclosed bit (ONLY while
 * release - last_bit_first_crossing < same_span: physical proof the same flash
 * could still be on!) OR initiate a new 0-bit > last_bit. */
static bool INFRARED_FAST_CODE
feed_lit_observation(InfraredDecoder *decoder, uint32_t release, uint32_t crossing,
                     uint32_t same_span, uint32_t earliest_new, uint32_t earliest_same,
                     uint32_t latest, int32_t q_excess, bool is_sat)
{
    uint32_t e_new = earliest_new - INFRARED_PULSE_JITTER_CYCLES;
    uint32_t e_same = earliest_same - INFRARED_PULSE_JITTER_CYCLES;
    uint32_t l_obs = latest + INFRARED_PULSE_JITTER_CYCLES;

    if (!decoder->receiving_byte) {
        decoder->hyps[0] = (InfraredByteHypothesis){
            .start_earliest = e_new,
            .start_latest = l_obs,
            .last_bit_first_crossing = crossing,
            .zero_bits = 1u,
            .last_bit = 0u,
            .last_bit_closed = false
        };
        decoder->hyp_count = 1u;
        decoder->byte_peak_q = q_excess;
        decoder->byte_start_r_bg = decoder->r_bg;
        decoder->byte_saturated = is_sat;
        decoder->receiving_byte = true;
        sync_hypothesis_envelope(decoder);
        return true;
    }

    InfraredByteHypothesis next[INFRARED_MAX_HYPOTHESES];
    unsigned next_count = 0;

    for (unsigned hi = 0; hi < decoder->hyp_count; ++hi) {
        const InfraredByteHypothesis *h = &decoder->hyps[hi];
        /* Branch 1: continue h->last_bit ONLY if unclosed AND the same flash could
         * physically still be active at `release` (< same_span after first crossing). */
        if (!h->last_bit_closed &&
            (int32_t)(release - h->last_bit_first_crossing) < (int32_t)same_span) {
            unsigned bit = h->last_bit;
            uint32_t ea = e_same - bit * MAXIMUM_BIT_CYCLES;
            uint32_t la = l_obs - bit * MINIMUM_BIT_CYCLES;
            uint32_t ne = later(ea, h->start_earliest) ? ea : h->start_earliest;
            uint32_t nl = earlier(la, h->start_latest) ? la : h->start_latest;
            if (!later(ne, nl)) {
                insert_hypothesis(next, &next_count, ne, nl, h->last_bit_first_crossing,
                                  h->zero_bits, (uint8_t)bit);
            }
        }
        /* Branch 2: start a new 0-bit strictly after h->last_bit. */
        for (unsigned bit = (unsigned)h->last_bit + 1u; bit < 9u; ++bit) {
            uint32_t ea = e_new - bit * MAXIMUM_BIT_CYCLES;
            uint32_t la = l_obs - bit * MINIMUM_BIT_CYCLES;
            uint32_t ne = later(ea, h->start_earliest) ? ea : h->start_earliest;
            uint32_t nl = earlier(la, h->start_latest) ? la : h->start_latest;
            if (later(ne, nl)) continue;
            uint16_t nz = (uint16_t)(h->zero_bits | (1u << bit));
            insert_hypothesis(next, &next_count, ne, nl, crossing, nz, (uint8_t)bit);
        }
    }

    if (!next_count) {
        return false;
    }
    memcpy(decoder->hyps, next, next_count * sizeof(next[0]));
    decoder->hyp_count = (uint8_t)next_count;
    if (q_excess > decoder->byte_peak_q) {
        decoder->byte_peak_q = q_excess;
    }
    decoder->byte_saturated |= is_sat;
    sync_hypothesis_envelope(decoder);
    return true;
}

static bool INFRARED_FAST_CODE
emit_hypothesis(InfraredDecoder *decoder, const InfraredByteHypothesis *best,
                uint32_t cycle, bool crossed_floating, InfraredDecodedByte *byte)
{
    uint32_t start_ref = best->start_earliest + (best->start_latest - best->start_earliest) / 2u;
    uint32_t est_end = start_ref + 9u * NOMINAL_BIT_CYCLES + NOMINAL_BIT_CYCLES / 2u;
    byte->completed_cycle = earlier(est_end, cycle) ? est_end : cycle;
    byte->value = (uint8_t)(~(best->zero_bits >> 1) ^ 0xaau);
    byte->errors = 0;

    int32_t r_cross = crossing_rate(decoder, crossed_floating);
    int32_t rc8 = r_cross >> 8;
    if (rc8 < 1) rc8 = 1;
    decoder->byte_peak_depth = (__builtin_expect(decoder->byte_peak_q >= 0 && decoder->byte_peak_q <= Q_SCALE * 4, 1))
        ? (decoder->byte_peak_q * 4096) / rc8
        : (int32_t)(((int64_t)decoder->byte_peak_q * 4096) / rc8);

    sync_telemetry_fields(decoder, decoder->quiet_d_est ? decoder->quiet_d_est : 240, crossed_floating);
    decoder->receiving_byte = false;
    decoder->hyp_count = 0;
    decoder->byte_saturated = false;
    decoder->framing_errors = 0;
    return true;
}

static bool __attribute__((noinline)) INFRARED_FAST_CODE
decode_observation_active(InfraredDecoder *decoder, const InfraredDelayedObservation *item,
                          int32_t q_thresh, bool promote_pair, bool next_decaying_tail,
                          InfraredDecodedByte *byte)
{
    uint32_t crossing = item->end_cycle;
    uint16_t dur = item->duration;
    uint32_t release = crossing - dur;
    int32_t d_hi = delayed_d_hi(item);
    int32_t q_excess = item->q_excess;
    int32_t r_excess = item->r_lo - item->preceding_r_bg;
    int32_t r_excess_hi = item->r_hi - item->preceding_r_bg;
    int32_t r_thresh = div_shl8(q_thresh, d_hi > 8 ? d_hi : 8);
    if (r_thresh < 256) r_thresh = 256;

    decoder->processed_cycle = crossing;

    bool illuminated = q_excess > q_thresh || promote_pair;
    /* Ambient-invariant saturation / tail-risk detector: requires strong excess
     * charge AND either overwhelming single-sample trip dominance (>= 5/6 Q_SCALE,
     * i.e. I_sig >= 5x background+pulldown whether floating or barely pulled) or
     * fast discharge (d_hi <= 240 cyc = 1.0 us), so moderate 40 uA pulses under
     * 100/120 Hz flicker stay cleanly unsaturated while tail-risk flashes always
     * enter carrier-tail recovery. */
    bool is_sat = illuminated &&
                  (q_excess >= (Q_SCALE * 5) / 6 ||
                   (d_hi <= 240 && q_excess >= (Q_SCALE * 3) / 4) ||
                   (item->crossed_floating && d_hi <= 100 && q_excess >= Q_SCALE / 2));

    /* Post-TX / rearm carrier-tail suppression in photocurrent rate space.
     * Tracks upper-bound r_excess_hi so bus stalls (large gap -> depressed r_lo)
     * can never create a false rising edge on the subsequent unstalled sample. */
    if (decoder->rearm_recovery) {
        if (!illuminated) {
            uint8_t dark_cnt = decoder->recovering_quiet & 0x0fu;
            uint8_t elev_cnt = decoder->recovering_quiet >> 4;
            bool genuinely_dark = (q_excess <= q_thresh / 2) &&
                                  (decoder->rearm_recovery == 1u || r_excess_hi <= r_thresh);
            if (genuinely_dark) {
                /* On sample 0 (rearm_recovery == 1u with no elevated sample seen),
                 * clear immediately so there is zero latency when no tail exists.
                 * Once a post-TX tail or sub-threshold elevation has been seen,
                 * require two consecutive genuinely dark samples (q_excess <= q_th/2)
                 * before exiting so a decaying tail can never hand off into
                 * promote_pair territory and fabricate a phantom START bit. */
                if ((decoder->rearm_recovery == 1u && elev_cnt == 0u) || ++dark_cnt >= 2u) {
                    decoder->rearm_recovery = 0;
                    decoder->recovering_quiet = 0;
                    decoder->previous_r_excess = 0;
                } else {
                    decoder->recovering_quiet = (uint8_t)((elev_cnt << 4) | dark_cnt);
                    if (decoder->rearm_recovery == 2u && r_excess_hi < decoder->previous_r_excess) {
                        decoder->previous_r_excess = r_excess_hi > 0 ? r_excess_hi : 0;
                    }
                    return false;
                }
            } else if (++elev_cnt >= 4u) {
                /* Four sub-threshold elevated samples after REARM (q_excess in
                 * (q_th/2 .. q_th]) prove either a flat ambient rise during TX
                 * (e.g. 120 Hz flicker crest) or a slow post-TX tail plateau:
                 * absorb the baseline into r_bg and refresh ready slots so
                 * promote_pair never fires on stale post-REARM excess. */
                int32_t r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
                int32_t next_bg = item->r_dark - r_half;
                if (next_bg > decoder->r_bg) {
                    decoder->r_bg = next_bg;
                }
                for (unsigned k = 0; k < decoder->ready_count; ++k) {
                    unsigned si = (decoder->delayed_head + k) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u);
                    InfraredDelayedObservation *sl = &decoder->delayed[si];
                    sl->preceding_r_bg = decoder->r_bg;
                    sl->q_excess = sl->q_lo - mul_shr8(decoder->r_bg, delayed_d_hi(sl));
                }
                decoder->rearm_recovery = 0;
                decoder->recovering_quiet = 0;
                decoder->previous_r_excess = 0;
            } else {
                decoder->recovering_quiet = (uint8_t)(elev_cnt << 4);
                if (decoder->rearm_recovery == 2u && r_excess_hi < decoder->previous_r_excess) {
                    decoder->previous_r_excess = r_excess_hi;
                }
                return false;
            }
        } else if (decoder->rearm_recovery == 1u) {
            if (next_decaying_tail) {
                decoder->rearm_recovery = 2u;
                decoder->recovering_quiet = 0;
                decoder->rearm_tail_start = release;
                decoder->pulse.peak_r = r_excess_hi;
                decoder->previous_r_excess = r_excess_hi;
                return false;
            }
            decoder->rearm_recovery = 0;
            decoder->recovering_quiet = 0;
        } else {
            decoder->recovering_quiet = 0;
            int32_t min_jump = r_thresh;
            if (decoder->previous_r_excess / 4 > min_jump) {
                min_jump = decoder->previous_r_excess / 4;
            }
            if ((r_excess - decoder->previous_r_excess) <= min_jump) {
                /* Track genuine tail decay: whenever upper-bound rate drops
                 * meaningfully below previous_r_excess, reset the plateau timer.
                 * If an unsaturated post-REARM signal stays completely flat for
                 * >= 3600 cyc (15 us) with no further decay (even after a brief
                 * sample-0 self-TX tail), it is an ambient rise during TX/EEPROM
                 * write, not an ongoing carrier tail. */
                if (r_excess_hi < decoder->previous_r_excess) {
                    if (r_excess_hi < decoder->previous_r_excess - (r_thresh >> 2) ||
                        r_excess_hi * 8 < decoder->previous_r_excess * 7) {
                        decoder->rearm_tail_start = crossing;
                    }
                    decoder->previous_r_excess = r_excess_hi;
                }
                uint32_t flat_elapsed = (uint32_t)(crossing - decoder->rearm_tail_start);
                bool flat_step = flat_elapsed >= 3600u &&
                                 r_excess_hi * 4 >= decoder->previous_r_excess * 3;
                if (!flat_step && flat_elapsed < 60000u) {
                    return false;
                }
                reset_for_reacquire(decoder);
                return false;
            }
            /* Unsaturated reply flash rising above a residual decaying self-TX tail:
             * test saturation on the net reply charge above the tail floor; if the
             * reply itself is unsaturated (e.g. 12 uA riding a 14 uA tail), hand off
             * the tail floor into r_bg so subsequent 1-bits stay quiet while
             * resolve_prior_block() tracks the decay smoothly back down. */
            if (decoder->previous_r_excess > 0) {
                int32_t handoff = decoder->previous_r_excess;
                int32_t net_q = q_excess - (int32_t)(((int64_t)handoff * d_hi) >> 8);
                bool net_sat = (net_q >= (Q_SCALE * 5) / 6 ||
                                (d_hi <= 240 && net_q >= (Q_SCALE * 3) / 4) ||
                                (item->crossed_floating && d_hi <= 100 && net_q >= Q_SCALE / 2));
                if (!net_sat) {
                    decoder->r_bg += handoff;
                    q_excess = net_q;
                    r_excess -= handoff;
                    r_excess_hi -= handoff;
                    is_sat = false;
                    for (unsigned k = 0; k < decoder->ready_count; ++k) {
                        unsigned si = (decoder->delayed_head + k) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u);
                        InfraredDelayedObservation *sl = &decoder->delayed[si];
                        sl->preceding_r_bg = decoder->r_bg;
                        sl->q_excess = sl->q_lo - mul_shr8(decoder->r_bg, delayed_d_hi(sl));
                    }
                }
            }
            decoder->rearm_recovery = 0;
            decoder->pulse.peak_r = 0;
        }
    }

    if (illuminated) {
        if (decoder->consecutive_lit < 255u) decoder->consecutive_lit++;
    } else {
        decoder->consecutive_lit = 0;
        decoder->framing_errors = 0;
        decoder->quiet_d_est = (uint16_t)d_hi;
    }

    /* Update live noise ONLY on strictly contiguous idle quiet observations
     * belonging to the current ambient plateau (never across a step-down prefix
     * and never on the sub-threshold leading edge of an incoming optical flash). */
    if (!illuminated && !decoder->receiving_byte && !decoder->pulse.active &&
        !decoder->recovering && !decoder->non_irda_squelch &&
        item->preceding_r_bg == decoder->r_bg) {
        bool flash_ahead = false;
        if (q_excess > 0) {
            unsigned avail = decoder->ready_count + decoder->prior_count + decoder->current_count;
            unsigned look = avail < 2u ? avail : 2u;
            for (unsigned k = 0; k < look; ++k) {
                const InfraredDelayedObservation *nx =
                    &decoder->delayed[(decoder->delayed_head + k) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)];
                int32_t nd = delayed_d_hi(nx);
                int32_t nq = k < decoder->ready_count
                    ? nx->q_excess : (nx->q_lo - mul_shr8(decoder->r_bg, nd));
                if (nq > charge_threshold(decoder, nd, nx->crossed_floating, true)) {
                    flash_ahead = true;
                    break;
                }
            }
        }
        if (flash_ahead) {
            reset_quiet_window(decoder);
        } else {
            track_quiet_noise(decoder, item, release);
        }
    } else {
        reset_quiet_window(decoder);
    }

    /* Record quiet witness bound: a quiet observation of duration >= MIN_PULSE
     * proves any subsequent flash began no earlier than max(crossing - MIN_PULSE - JITTER,
     * release - RELEASE_LEAD). */
    if (!illuminated && !decoder->recovering && dur >= INFRARED_MIN_PULSE_CYCLES) {
        uint32_t qb = crossing - INFRARED_MIN_PULSE_CYCLES - INFRARED_INPUT_JITTER_CYCLES;
        uint32_t from_rel = release - INFRARED_RELEASE_LEAD_CYCLES;
        if (later(from_rel, qb)) qb = from_rel;
        decoder->quiet_bound = qb;
        decoder->quiet_ready = true;
    }

    bool completed = false;

    /* Handle quiet observations: close open pulse/bit and retire finished byte.
     * Require either genuinely dark quiet (<= q_thresh/2) or 2 consecutive quiet
     * samples to clear `recovering`, so noisy zero-crossings on the tip of a
     * long 940nm tau2 carrier tail never re-trigger fake bits. */
    if (!illuminated) {
        decoder->non_irda_in_mark = false;
        if (decoder->non_irda_squelch && later(release, decoder->non_irda_until)) {
            decoder->non_irda_squelch = false;
        }
        decoder->pulse.active = false;
        decoder->pulse.saturated = false;
        if (decoder->recovering) {
            /* Only clear recovering when upper-bound r_excess_hi proves the diode
             * is actually dark, so a bus stall (large gap -> depressed q_excess)
             * on a decaying floating tail can never clear recovering prematurely! */
            if (r_excess_hi <= r_thresh &&
                (q_excess <= q_thresh / 2 || ++decoder->recovering_quiet >= 2u)) {
                decoder->recovering = false;
                decoder->recovering_quiet = 0;
                decoder->pulse.peak_r = 0;
                decoder->previous_r_excess = 0;
            } else if (r_excess_hi < decoder->previous_r_excess) {
                decoder->previous_r_excess = r_excess_hi;
            }
        } else {
            decoder->pulse.peak_r = 0;
            decoder->previous_r_excess = 0;
        }
        for (unsigned hi = 0; hi < decoder->hyp_count; ++hi) {
            decoder->hyps[hi].last_bit_closed = true;
        }
        if (decoder->receiving_byte) {
            uint32_t stop_end = decoder->start_latest + 9u * MAXIMUM_BIT_CYCLES +
                                INFRARED_RELEASE_LEAD_CYCLES;
            if (later(release, stop_end)) {
                const InfraredByteHypothesis *best = select_best_hypothesis(decoder);
                completed = emit_hypothesis(decoder, best, crossing, item->crossed_floating, byte);
            }
        }
        return completed;
    }

    decoder->recovering_quiet = 0;

    /* Saturated pulse body tracking: stay inside the active saturated flash while
     * photocurrent stays >= 50% of peak rate and within max IrDA flash width;
     * if flat undecaying light persists past 1680 cyc (7.0 us — impossible for
     * any IrDA pulse, e.g. 38 kHz TV remote 3158-cyc mark or 600 us Face ID flood),
     * cancel the bogus byte immediately while holding recovery until light drops. */
    if (decoder->pulse.active && decoder->pulse.saturated) {
        bool flat_high = r_excess_hi >= decoder->pulse.peak_r / 2;
        bool within_width = (uint32_t)(crossing - decoder->pulse.first_release) < 1680u;
        if (flat_high && within_width) {
            if (r_excess > decoder->pulse.peak_r) decoder->pulse.peak_r = r_excess;
            decoder->last_sat_crossing = crossing;
            decoder->previous_r_excess = r_excess_hi;
            return false;
        }
        if (!within_width && r_excess >= decoder->pulse.peak_r / 2) {
            int32_t peak = decoder->pulse.peak_r;
            reset_framing(decoder);
            decoder->recovering = true;
            decoder->pulse.peak_r = peak;
            decoder->first_sat_release = release;
            decoder->last_sat_crossing = crossing;
            decoder->previous_r_excess = r_excess_hi;
            decoder->non_irda_squelch = true;
            decoder->non_irda_in_mark = true;
            decoder->non_irda_run_start = decoder->pulse.first_release;
            decoder->non_irda_until = crossing + 8400u;
            return false;
        }
        decoder->pulse.active = false;
        decoder->pulse.saturated = false;
        decoder->recovering = true;
        decoder->recovering_quiet = 0;
        for (unsigned hi = 0; hi < decoder->hyp_count; ++hi) {
            decoder->hyps[hi].last_bit_closed = true;
        }
    }

    /* Post-saturation diode recovery tail suppression in photocurrent rate space:
     * tracks upper-bound r_excess_hi and tests rising_flash on lower-bound r_excess
     * so bus stalls during carrier tails can never trigger a false next-bit rise. */
    if (decoder->recovering) {
        int32_t min_jump = r_thresh;
        if (decoder->previous_r_excess / 2 > min_jump) {
            min_jump = decoder->previous_r_excess / 2;
        }
        bool rising_flash = (r_excess - decoder->previous_r_excess) > min_jump;
        bool past_deadtime = (uint32_t)(crossing - decoder->first_sat_release) >= MINIMUM_BIT_CYCLES - 450u;
        if (!(rising_flash && past_deadtime)) {
            uint32_t since_sat = (uint32_t)(crossing - decoder->last_sat_crossing);
            /* If light stays flat and undecaying (never drops below half peak)
             * for > 1.5 bits on an unconfirmed start bit, this is a step increase
             * in ambient light, not a decaying flash tail: reacquire cleanly. */
            if (decoder->pulse.peak_r > 0 && since_sat >= 3000u &&
                r_excess >= decoder->pulse.peak_r / 2 &&
                (!decoder->receiving_byte || decoder->zero_bits <= 3u)) {
                reset_for_reacquire(decoder);
                return false;
            }
            if (since_sat >= 12u * MAXIMUM_BIT_CYCLES) {
                if (!decoder->receiving_byte) {
                    reset_for_reacquire(decoder);
                    return false;
                }
                return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
            }
            if (decoder->receiving_byte && decoder->zero_bits != 1u) {
                uint32_t stop_end = decoder->start_latest + 9u * MAXIMUM_BIT_CYCLES +
                                    INFRARED_RELEASE_LEAD_CYCLES;
                if (later(release, stop_end)) {
                    const InfraredByteHypothesis *best = select_best_hypothesis(decoder);
                    completed = emit_hypothesis(decoder, best, crossing, item->crossed_floating, byte);
                }
            }
            if (r_excess_hi < decoder->previous_r_excess) {
                decoder->previous_r_excess = r_excess_hi;
            }
            return completed;
        }
        decoder->recovering = false;
    }

    /* Non-IrDA continuous-carrier burst squelch (e.g. 38 kHz NEC TV remote):
     * stays active for 25 us (6000 cyc) after a rejected >= 1680-cyc flat mark,
     * refreshing ONLY on subsequent >= 1680-cyc continuous marks (never on short
     * real IrDA pulses!), and immediately reacquiring if unbroken light persists
     * >= 4500 cyc (permanent ambient step). */
    if (decoder->non_irda_squelch) {
        if (!decoder->non_irda_in_mark) {
            if (later(release, decoder->non_irda_until)) {
                decoder->non_irda_squelch = false;
            } else {
                decoder->non_irda_in_mark = true;
                decoder->non_irda_run_start = release;
                return false;
            }
        } else {
            uint32_t mark_dur = (uint32_t)(crossing - decoder->non_irda_run_start);
            if (mark_dur >= 4500u) {
                reset_for_reacquire(decoder);
                return false;
            }
            if (mark_dur >= 1680u) {
                decoder->non_irda_until = crossing + 8400u;
            }
            return false;
        }
    }

    /* Compute onset bounds for this illuminated observation. */
    uint32_t earliest_new = release - INFRARED_RELEASE_LEAD_CYCLES - INFRARED_MAX_PULSE_CYCLES;
    if (decoder->quiet_ready && !later(decoder->quiet_bound, earliest_new)) {
        decoder->quiet_ready = false;
    }
    if (decoder->quiet_ready) {
        if (later(decoder->quiet_bound, earliest_new)) {
            earliest_new = decoder->quiet_bound;
        }
        decoder->quiet_ready = false;
    }
    /* Below Nyquist half-bit (1025 cyc), 2 samples cannot span a full bit period,
     * so full stretched widths (up to 1450 cyc) safely continue the same bit;
     * on slow unsaturated pads (d >= 800, where T_sample = d + ~110 cyc approaches
     * half-bit), cap at 700 cyc so a tiny precursor dip on a split bit cannot let
     * the preceding bit slot out-score the true bit; at >= 1025 cyc, cap at 560 cyc. */
    uint32_t same_span = decoder->quiet_d_est >= (MINIMUM_BIT_CYCLES / 2u)
        ? 560u
        : ((decoder->quiet_d_est >= 800u && !is_sat && !decoder->byte_saturated)
           ? 700u : MAX_STRETCHED_PULSE_CYCLES);
    uint32_t earliest_same = release - INFRARED_RELEASE_LEAD_CYCLES - same_span;
    uint32_t latest = crossing + INFRARED_INPUT_JITTER_CYCLES;

    /* Reject weak trailing carrier-tail/PWM/PFM ripples inside an already-strong
     * byte: in a saturated byte, reject ripples < 25% of peak (<= 3x thresh);
     * in a strong unsaturated byte (peak >= 50% Q_SCALE), reject barely-above-
     * threshold (< 20% of peak AND <= 1.5x thresh) post-TX PFM / Gaussian / deadzone
     * glitches without ever affecting weak pulses or split pulses (>= 25% peak). */
    bool tail_ripple = decoder->receiving_byte && !is_sat &&
                       ((decoder->byte_saturated &&
                         q_excess * 4 < decoder->byte_peak_q &&
                         q_excess <= q_thresh * 3) ||
                        (decoder->byte_peak_q >= Q_SCALE / 2 &&
                         q_excess * 5 < decoder->byte_peak_q &&
                         q_excess * 2 <= q_thresh * 3));
    if (tail_ripple) {
        return completed;
    }

    /* If an unconfirmed, barely-above-threshold START blip (zero_bits == 1,
     * unsaturated, <= 2x quiet-line threshold) is followed >= 0.5 bits later by
     * an overwhelmingly stronger (>= 6x charge) flash, the blip was a stale-
     * baseline flicker/tail artifact rather than a real START bit from the same
     * LED: restart framing on the real flash instead of swallowing it as bit 0.
     * Compare byte_peak_q against the quiet-line threshold (quiet_d_est), not
     * the incoming saturated flash's d_hi=8 threshold where PWM allowance drops
     * to zero. (Adjacent split-START samples are < 0.5 bits apart and merge.) */
    int32_t q_th_ref = q_thresh;
    if (decoder->receiving_byte && decoder->zero_bits == 1u && !decoder->byte_saturated) {
        int32_t q_th_quiet = charge_threshold(
            decoder, decoder->quiet_d_est > 16u ? (int32_t)decoder->quiet_d_est : d_hi,
            item->crossed_floating, true);
        if (q_th_quiet > q_th_ref) q_th_ref = q_th_quiet;
        if (decoder->byte_peak_q <= q_th_ref * 2 &&
            (is_sat || q_excess >= q_th_ref * 4) &&
            q_excess >= decoder->byte_peak_q * 6 &&
            ((decoder->hyp_count > 0u && decoder->hyps[0].last_bit_closed) ||
             (int32_t)(release - decoder->start_latest) >= 600)) {
            decoder->receiving_byte = false;
            decoder->hyp_count = 0;
        }
    }

    if (!feed_lit_observation(decoder, release, crossing, same_span,
                              earliest_new, earliest_same, latest, q_excess, is_sat)) {
        bool retired_early = false;
        if (decoder->receiving_byte && !completed && decoder->hyp_count) {
            uint32_t p_lat = latest + INFRARED_PULSE_JITTER_CYCLES;
            uint32_t min_next_start = 10u * MINIMUM_BIT_CYCLES - 250u;
            uint32_t min_from_latest = 9u * MINIMUM_BIT_CYCLES - 200u;
            /* Prefer hypotheses that strictly satisfy crossing - start_earliest >= 10*MIN_BIT
             * (since start_earliest already includes -PULSE_JITTER), falling back to p_lat
             * slack only when extreme baud skew (< -3.5%) leaves no strict candidate. */
            const InfraredByteHypothesis *best_ret = NULL;
            for (unsigned pass = 0; pass < 2u && !best_ret; ++pass) {
                uint32_t max_ret_w = 0;
                for (unsigned hi = 0; hi < decoder->hyp_count; ++hi) {
                    const InfraredByteHypothesis *h = &decoder->hyps[hi];
                    if (!h->last_bit_closed) continue;
                    bool ok = pass == 0
                        ? ((int32_t)(crossing - h->start_earliest) >= (int32_t)(10u * MINIMUM_BIT_CYCLES))
                        : ((int32_t)(p_lat - h->start_earliest) >= (int32_t)min_next_start);
                    if (ok && (int32_t)(crossing - h->start_latest) >= (int32_t)min_from_latest) {
                        uint32_t w = h->start_latest - h->start_earliest;
                        if (w > max_ret_w) max_ret_w = w;
                    }
                }
                for (unsigned hi = 0; hi < decoder->hyp_count; ++hi) {
                    const InfraredByteHypothesis *h = &decoder->hyps[hi];
                    if (!h->last_bit_closed) continue;
                    bool ok = pass == 0
                        ? ((int32_t)(crossing - h->start_earliest) >= (int32_t)(10u * MINIMUM_BIT_CYCLES))
                        : ((int32_t)(p_lat - h->start_earliest) >= (int32_t)min_next_start);
                    if (ok && (int32_t)(crossing - h->start_latest) >= (int32_t)min_from_latest) {
                        uint32_t w = h->start_latest - h->start_earliest;
                        if ((w < 280u && w * 2u < max_ret_w) || w * 5u < max_ret_w * 2u) continue;
                        if (!best_ret || popcount16(h->zero_bits) < popcount16(best_ret->zero_bits) ||
                            (popcount16(h->zero_bits) == popcount16(best_ret->zero_bits) &&
                             w > (best_ret->start_latest - best_ret->start_earliest))) {
                            best_ret = h;
                        }
                    }
                }
            }
            if (best_ret) {
                completed = emit_hypothesis(decoder, best_ret, crossing, item->crossed_floating, byte);
                feed_lit_observation(decoder, release, crossing, same_span,
                                     earliest_new, earliest_same, latest, q_excess, is_sat);
                retired_early = true;
            }
        }
        if (!retired_early) {
            if (!decoder->byte_saturated && decoder->consecutive_lit >= 16u) {
                /* Unbroken unsaturated illumination across >= 16 samples with no
                 * quiet STOP bit is a slow-pad upward ambient step, not IrDA:
                 * reacquire cleanly without emitting a phantom 0xAA or framing error. */
                reset_for_reacquire(decoder);
                return false;
            }
            if (decoder->receiving_byte && decoder->zero_bits == 1u &&
                !decoder->byte_saturated && decoder->byte_peak_q <= q_th_ref * 2 &&
                (is_sat || q_excess >= decoder->byte_peak_q * 4)) {
                decoder->receiving_byte = false;
                decoder->hyp_count = 0;
                feed_lit_observation(decoder, release, crossing, same_span,
                                     earliest_new, earliest_same, latest, q_excess, is_sat);
            } else {
                return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
            }
        }
    }

    if (is_sat) {
        decoder->pulse.active = true;
        decoder->pulse.saturated = true;
        decoder->pulse.first_release = release;
        decoder->pulse.peak_r = r_excess;
        decoder->first_sat_release = release;
        decoder->last_sat_crossing = crossing;
    }
    decoder->previous_r_excess = r_excess_hi;
    return completed;
}

/* Update background rate r_bg from the finalized ~1-bit prior lookahead block
 * using symmetric PWM-midpoint tracking and release observations for decoding. */
static void __attribute__((noinline)) INFRARED_FAST_CODE resolve_prior_block(InfraredDecoder *decoder)
{
    unsigned count = decoder->prior_count;
    if (!count) return;

    int32_t prior_min_lo = decoder->prior_min_lo;
    int32_t prior_min_hi = decoder->prior_min_hi;
    int32_t prior_min_clean = decoder->prior_min_clean;
    int32_t prior_dark;
    if (count >= 3u && decoder->prior_min2_hi < INT32_MAX) {
        prior_dark = decoder->prior_min2_hi;
    } else if (decoder->current_count > 0u) {
        /* Slow pad (count < 3): reject single-sample noise/PFM downward spikes
         * by taking the 2nd-darkest across prior and current blocks. */
        prior_dark = prior_min_hi > decoder->cur_min_hi ? prior_min_hi : decoder->cur_min_hi;
    } else {
        prior_dark = prior_min_hi;
    }
    int32_t prior_max = decoder->prior_max_lo;
    int32_t cur_min_lo = decoder->current_count ? decoder->cur_min_lo : prior_min_lo;
    int32_t old_r_bg = decoder->r_bg;
    int32_t r_bg = old_r_bg;
    int32_t r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
    /* On high-frequency periodic interference (e.g. 100 kHz CFL, ~4 samples/cycle),
     * a 3-sample block sees at most 1 trough sample, so prior_min2_hi sits near the
     * midpoint; take the 2nd-darkest across prior+current blocks (still immune to
     * single-sample downward glitches) to anchor downward tracking at the true trough. */
    if (r_half > 0 && count >= 3u && decoder->current_count > 0u) {
        int32_t pair_min2 = prior_min_hi > decoder->cur_min_hi ? prior_min_hi : decoder->cur_min_hi;
        if (pair_min2 < prior_dark) {
            prior_dark = pair_min2;
        }
    }

    /* Use the quietest (longest) duration in the prior block as d_rep so a
     * 17-cycle saturated flash at delayed_head can NEVER inflate r_th by 20x! */
    int32_t d_rep = decoder->prior_max_d > 16 ? decoder->prior_max_d : 16;
    bool rep_floating = decoder->prior_max_d_floating;
    int32_t q_th = charge_threshold(decoder, d_rep, rep_floating, true);
    int32_t r_th = div_shl8(q_th, d_rep);

    bool in_sat_tail = decoder->recovering || decoder->pulse.saturated ||
                       decoder->rearm_recovery || decoder->non_irda_squelch;
    bool in_active_tail = decoder->recovering || decoder->pulse.saturated ||
                          decoder->rearm_recovery == 2u || decoder->non_irda_squelch;
    /* Upward gentle quiet drift uses unstalled (or deadzone) minimum rates only:
     * never use prior_max (a sub-threshold split pulse half must never drag r_bg up!).
     * Even when a block contains a pulse, its darkest quiet sample (clean_base <= r_bg + r_th)
     * tracks rising 100/120 Hz flicker smoothly across the byte. */
    bool quiet_block = prior_max <= r_bg + r_th;
    int32_t clean_base = prior_min_clean < INT32_MAX ? prior_min_clean : prior_min_lo;
    /* If a quiet block spans both troughs and peaks of continuous ripple/HF-PWM
     * (clean_base in lower half AND prior_max - clean_base >= r_half), clean_base
     * is r_off(t), so the midpoint is clean_base + r_half (never uses prior_max!).
     * On non-quiet (pulse-containing) blocks, require !in_active_tail && !prior_has_sat
     * and use strict ALL-sample lower bound prior_min_lo so a stalled quiet sample
     * can NEVER be skipped in favor of a pulse sample. */
    int32_t pair_min_lo = (decoder->current_count > 0u && cur_min_lo < prior_min_lo)
        ? cur_min_lo : prior_min_lo;
    int32_t quiet_hi_target;
    if (r_half > 0 && quiet_block &&
        clean_base <= r_bg + (r_half >> 1) &&
        (prior_max - clean_base) >= r_half) {
        /* Cap clean_base + r_half by prior_max - r_half: identical for square-wave
         * PWM spanning [r_off, r_on], while preventing rising half-cycles of 50 kHz
         * sinusoidal CFL ballast from overshooting the midpoint into the crest. */
        int32_t lo_mid = clean_base + r_half;
        int32_t hi_mid = prior_max - r_half;
        quiet_hi_target = lo_mid < hi_mid ? lo_mid : hi_mid;
    } else if (quiet_block && !(decoder->rearm_recovery == 1u && count < 3u && decoder->current_count > 0u)) {
        quiet_hi_target = clean_base - r_half;
    } else {
        quiet_hi_target = pair_min_lo - r_half;
    }
    /* On non-quiet (pulse-containing) blocks, require BOTH prior and current blocks
     * (min of both > r_bg) so a single noisy/split weak-pulse block never drags r_bg
     * up, while rising 100/120 Hz flicker tracks smoothly across every byte.
     * Right after TX REARM (rearm_recovery == 1u), ONLY update r_bg if the ENTIRE
     * prior block is flat-quiet relative to quiet_hi_target (prior_max <= target +
     * r_th/2): flat ambient rises during TX track immediately without triggering
     * promote_pair phantom bytes, while decaying self-TX tails keep old r_bg so
     * next_decaying_tail sees the full tail un-decapitated. */
    bool rearm_flat_quiet = decoder->rearm_recovery == 1u &&
                            quiet_hi_target <= r_bg + r_th &&
                            prior_max <= quiet_hi_target + (r_th >> 1) &&
                            decoder->current_count > 0u && cur_min_lo - r_half > r_bg;
    bool gentle_quiet_min = quiet_hi_target > r_bg &&
                            (decoder->rearm_recovery == 1u
                                 ? (quiet_block || rearm_flat_quiet)
                                 : (quiet_block ||
                                    (!in_active_tail && !decoder->prior_has_sat &&
                                     !(d_rep >= 800 &&
                                       quiet_hi_target >
                                           (decoder->receiving_byte ? decoder->byte_start_r_bg : r_bg) +
                                               (r_th >> 2)) &&
                                     quiet_hi_target <= r_bg + r_th &&
                                     decoder->current_count > 0u && cur_min_lo - r_half > r_bg)));

    /* On slow pads (d >= 800), consecutive 50/50-split 0-bit pulses (e.g.
     * START + b0 + b1 in 0xde / 0xfa) produce 6+ flat elevated samples across
     * two consecutive 2000-cycle blocks (cnt=3, cur=3) while idle (!receiving_byte).
     * Never jump r_bg on slow-pad flat blocks; genuine slow-pad upward ambient
     * steps stay unbroken past the STOP bit (consecutive_lit >= 16, !last_bit_closed)
     * and reacquire cleanly in decode_observation_active(). */
    bool flat_block = count >= 3u && decoder->prior_span_cyc >= 1400u &&
                      (prior_max - prior_min_lo) <= r_th * 2 &&
                      decoder->quiet_d_est < 800u && d_rep < 800;
    /* During post-saturation recovery (e.g. 500 uA close-range DS while ambient
     * rises +25%), a genuine decaying carrier tail drops monotonically across
     * two 2083-cycle blocks; two consecutive flat, unsaturated blocks at the
     * same modest level (< 25% of pulse peak) prove a new ambient plateau and
     * break any recovering <-> stale-r_bg deadlock. */
    bool flat_recovery_plateau = decoder->recovering && !decoder->pulse.saturated &&
                                 !decoder->rearm_recovery && !decoder->non_irda_squelch &&
                                 flat_block && !decoder->prior_has_sat && !decoder->cur_has_sat &&
                                 decoder->current_count >= 2u &&
                                 cur_min_lo >= prior_min_lo - (r_th >> 1) &&
                                 (decoder->cur_max_lo - cur_min_lo) <= r_th * 2 &&
                                 (decoder->pulse.peak_r <= 0 ||
                                  (prior_min_lo - r_half - r_bg) * 4 < decoder->pulse.peak_r);
    /* Do NOT jump r_bg on count == 2 slow-pad blocks: on slow pads (T_sample
     * ~1000 cyc), any byte with START=0, b0=0 split 50/50 produces 4+ flat
     * elevated samples across prior+current before receiving_byte becomes true.
     * Genuine slow-pad upward ambient steps stay continuously lit past the
     * STOP bit (consecutive_lit >= 16, !last_bit_closed) and reacquire cleanly. */
    if ((!in_sat_tail || flat_recovery_plateau) &&
        prior_min_lo - r_half > r_bg && flat_block) {
        r_bg = prior_min_lo - r_half;
    } else if (!in_active_tail && gentle_quiet_min) {
        /* Every tracked candidate is <= r_bg + r_th (proven quiet baseline, never
         * a pulse or strong tail), so rising 100/120 Hz flicker keeps tracking
         * smoothly even mid-byte, right after TX REARM, and across deadzones. */
        if (quiet_block || count >= 3u || rearm_flat_quiet) {
            r_bg = quiet_hi_target;
        } else {
            int32_t step = (quiet_hi_target - r_bg) >> 1;
            r_bg += step > 0 ? step : 1;
        }
    } else {
        int32_t target = prior_dark + r_half;
        if (target < r_bg) {
            r_bg = target;
        }
    }

    /* Cancel an unconfirmed 1-2 bit fake start ONLY if the ambient step itself
     * (delta_q) is large enough to explain byte_peak_q (delta_q * 4 >= byte_peak_q),
     * so a small 0.5 uA tail/flicker drift can never murder a real 12+ uA byte. */
    int32_t cancel_step = decoder->byte_saturated ? (r_th * 3) : (r_th >> 1);
    int32_t step_q = r_bg > old_r_bg
        ? mul_shr8(r_bg - old_r_bg, d_rep) : 0;
    if (!flat_recovery_plateau && flat_block && r_bg > old_r_bg + cancel_step &&
        prior_min_lo - r_half > old_r_bg + cancel_step &&
        step_q * 4 >= decoder->byte_peak_q &&
        decoder->receiving_byte && decoder->zero_bits <= 3u) {
        reset_framing(decoder);
    } else if (decoder->receiving_byte && !decoder->byte_saturated &&
               decoder->zero_bits == 1u && r_half >= (r_th >> 5) &&
               r_bg > decoder->byte_start_r_bg + (r_th >> 2) &&
               decoder->byte_peak_q <= q_th + (q_th >> 1) &&
               mul_shr8(r_bg - decoder->byte_start_r_bg, d_rep) * 4 >= decoder->byte_peak_q &&
               decoder->byte_peak_q <=
                   q_th + mul_shr8(r_bg - decoder->byte_start_r_bg, d_rep)) {
        reset_framing(decoder);
    }

    /* Detect large bright->dark transition (>= 1.5x d_cal, matching track_quiet_noise)
     * after fast floating startup where startup poll quantization (~3/d_cal) could hide
     * sub-threshold PWM before live fast-noise (2 windows = ~0.4 ms) converges. */
    if (decoder->cal_d_ref && decoder->cal_d_ref < 360u &&
        d_rep * 2 > (int32_t)decoder->cal_d_ref * 3 &&
        decoder->noise_d_ref == decoder->cal_d_ref &&
        !decoder->r_i_guard) {
        decoder->r_i_guard = (Q_SCALE * 3) / (int32_t)decoder->cal_d_ref;
        decoder->fast_noise_pending = true;
    }

    decoder->r_bg = r_bg;

    /* Discard any partial quiet-noise window straddling a large ambient step
     * (e.g. Face ID 600 us turn-off on an exact block boundary), without ever
     * starving rail-noise tracking on post-transfer supply glitches. */
    if (r_bg < old_r_bg - r_th * 8 || r_bg > old_r_bg + r_th * 8) {
        reset_quiet_window(decoder);
    }

    /* On a sharp downward ambient step (e.g. end of a 600 us Face ID flood or
     * room lamp switch-off), observations in this block BEFORE the first dark
     * sample were captured while the bright level was still on: keep old_r_bg
     * for that prefix so the turn-off edge never fabricates a phantom 0x55 byte. */
    bool saw_dark = (r_bg >= old_r_bg - r_th);
    unsigned head = decoder->delayed_head;
    if (__builtin_expect(saw_dark && r_bg > -(1 << 20) && r_bg < (1 << 20), 1)) {
        if (__builtin_expect(head + count <= INFRARED_LOOKAHEAD_OBSERVATIONS &&
                             decoder->prior_max_d < 2048, 1)) {
            InfraredDelayedObservation *slot = &decoder->delayed[head];
            InfraredDelayedObservation *end_s = slot + count;
            for (; slot < end_s; ++slot) {
                int32_t sd = (int32_t)slot->duration - TRAIL_CYCLES;
                if (sd < 8) sd = 8;
                slot->preceding_r_bg = r_bg;
                slot->q_excess = slot->q_lo - ((r_bg * sd) >> 8);
            }
        } else {
            for (unsigned i = 0; i < count; ++i) {
                InfraredDelayedObservation *slot =
                    &decoder->delayed[(head + i) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)];
                int32_t sd = delayed_d_hi(slot);
                slot->preceding_r_bg = r_bg;
                slot->q_excess = slot->q_lo - (__builtin_expect(sd < 2048, 1)
                    ? ((r_bg * sd) >> 8) : (int32_t)(((int64_t)r_bg * sd) >> 8));
            }
        }
    } else {
        for (unsigned i = 0; i < count; ++i) {
            InfraredDelayedObservation *slot =
                &decoder->delayed[(head + i) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)];
            if (!saw_dark && slot->r_lo <= r_bg + r_th) {
                saw_dark = true;
            }
            int32_t eff_bg = saw_dark ? r_bg : old_r_bg;
            slot->preceding_r_bg = eff_bg;
            slot->q_excess = slot->q_lo - mul_shr8(eff_bg, delayed_d_hi(slot));
        }
    }

    decoder->ready_count += count;
    decoder->prior_count = 0;
}

static void INFRARED_FAST_CODE rotate_blocks(InfraredDecoder *decoder, uint32_t new_start)
{
    if (decoder->prior_count) {
        resolve_prior_block(decoder);
    }
    decoder->prior_count = decoder->current_count;
    decoder->prior_min_lo = decoder->cur_min_lo;
    decoder->prior_min_hi = decoder->cur_min_hi;
    decoder->prior_min2_hi = decoder->cur_min2_hi;
    decoder->prior_min_clean = decoder->cur_min_clean;
    decoder->prior_max_lo = decoder->cur_max_lo;
    decoder->prior_max_d = decoder->cur_max_d;
    decoder->prior_max_d_floating = decoder->cur_max_d_floating;
    decoder->prior_has_sat = decoder->cur_has_sat;
    decoder->prior_span_cyc = new_start - decoder->block_start;
    decoder->current_count = 0;
    decoder->block_start = new_start;
    reset_current_block_stats(decoder);
}

static bool __attribute__((noinline)) INFRARED_FAST_CODE
acquire_background(InfraredDecoder *decoder, const InfraredObservation *obs, const ObsMetrics *m)
{
    uint32_t crossing = obs->end_cycle;
    uint32_t release = crossing - obs->duration;

    /* Lazy r_pd initialization for legacy replay_state() fixtures. */
    if (decoder->r_pd == 0) {
        if (obs->floating_cycles > 0u) {
            int32_t f = (int32_t)obs->floating_cycles;
            int32_t p = m->d_hi > f ? m->d_hi - f : 16;
            int32_t alpha_q8 = decoder->floating_compensation_q8 < 224u
                ? (int32_t)decoder->floating_compensation_q8 : 0;
            int32_t denom = p + ((alpha_q8 * f) >> 8);
            if (denom < 16) denom = 16;
            decoder->r_pd = clamp_i32(((256 - alpha_q8) * Q_SCALE) / denom,
                                      MIN_R_PD, MAX_R_PD);
        } else {
            decoder->direct_pulled = true;
            decoder->r_pd = clamp_i32(R_SCALE / (m->d_hi > 16 ? m->d_hi : 16), MIN_R_PD, MAX_R_PD);
        }
        ObsMetrics rm = obs_to_charge_rate(decoder, obs);
        decoder->r_bg = rm.r_dark;
        if (decoder->jitter_allowance_q8 > NOMINAL_INPUT_VARIATION * 256u) {
            int32_t r_cross = crossing_rate(decoder, rm.crossed_floating);
            uint32_t ex_q8 = decoder->jitter_allowance_q8 - NOMINAL_INPUT_VARIATION * 256u;
            decoder->q_v_allow = (int32_t)(((int64_t)ex_q8 * r_cross) >> 16);
        }
        decoder->acquire_r_min_hi = rm.r_dark;
        decoder->acquire_start_cycle = release;
        decoder->sample_count = 1u;
        decoder->acquire_dips = 0u;
        return false;
    }

    if (decoder->sample_count == 0u) {
        decoder->r_bg = m->r_dark;
        decoder->acquire_r_min_hi = m->r_dark;
        decoder->acquire_start_cycle = release;
        decoder->sample_count = 1u;
        decoder->acquire_dips = 0u;
        return false;
    }

    int32_t q_excess = m->q_lo - (int32_t)(((int64_t)decoder->r_bg * m->d_hi) >> 8);
    int32_t q_thresh = charge_threshold(decoder, m->d_hi, m->crossed_floating, true);

    if (q_excess > q_thresh) {
        if (decoder->acquire_dips == 0u) {
            decoder->acquire_dip_start = release;
        }
        if (decoder->acquire_dips < 255u) decoder->acquire_dips++;
        if (decoder->acquire_dips >= 4u &&
            (uint32_t)(crossing - decoder->acquire_dip_start) >= ACQUIRE_DIP_SNAP_CYCLES) {
            decoder->r_bg = m->r_dark;
            decoder->acquire_r_min_hi = m->r_dark;
            decoder->acquire_start_cycle = release;
            decoder->sample_count = 1u;
            decoder->acquire_dips = 0u;
        }
        return false;
    }

    decoder->acquire_dips = 0u;
    if (m->r_dark < decoder->acquire_r_min_hi) {
        decoder->acquire_r_min_hi = m->r_dark;
    }
    int32_t r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
    int32_t lo_target = decoder->acquire_r_min_hi + r_half;
    int32_t hi_target = m->r_lo - r_half;
    if (lo_target < decoder->r_bg) {
        decoder->r_bg = lo_target;
    } else if (hi_target > decoder->r_bg) {
        decoder->r_bg = hi_target;
    }

    if (++decoder->sample_count >= ACQUIRE_MIN_SAMPLES &&
        (uint32_t)(crossing - decoder->acquire_start_cycle) >= ACQUIRE_MIN_CYCLES) {
        decoder->background_ready = true;
        decoder->block_start = release;
        reset_current_block_stats(decoder);
        return true;
    }
    return false;
}

static bool __attribute__((noinline)) INFRARED_FAST_CODE
drain_ready_observation_slow(InfraredDecoder *decoder, unsigned idx,
                             InfraredDelayedObservation *cur, int32_t q_th,
                             InfraredDecodedByte *byte)
{
    bool promote_pair = false;
    bool next_decaying_tail = false;
    unsigned total_avail = decoder->ready_count + decoder->prior_count + decoder->current_count;
    int32_t cur_d = delayed_d_hi(cur);

    /* Multi-sample lookahead on sample 0 after REARM: distinguish continuous
     * decaying self-TX tails (both unsaturated tails spanning >= 1100 cyc and
     * strong saturated tau2 tails staying >= 50% of initial rate past 1000 cyc
     * and spanning >= 1650 cyc) from genuine reply flashes arriving at sample 0. */
    if (decoder->rearm_recovery == 1u && cur->q_excess > q_th) {
        if (cur->flags & INFRARED_OBSERVATION_REARM) {
            /* Sample 0 right after hardware RECEIVE_TRANSMIT -> RECEIVE_LISTEN
             * rearm (~35-70 us after our own 940 nm LED turned off) precedes
             * any physically possible half-duplex reply (>= 140 us): any excess
             * already present on sample 0 is our own residual bulk-carrier tail
             * or an ambient rise during TX, never a peer START bit. */
            next_decaying_tail = true;
        } else if (total_avail >= 3u) {
        bool cur_sat = (cur->q_excess >= (Q_SCALE * 5) / 6 ||
                        (cur_d <= 240 && cur->q_excess >= (Q_SCALE * 3) / 4) ||
                        (cur->crossed_floating && cur_d <= 100 && cur->q_excess >= Q_SCALE / 2));
        uint32_t run_start = cur->end_cycle - cur->duration;
        uint32_t run_end = cur->end_cycle;
        int32_t init_r = cur->r_lo - cur->preceding_r_bg;
        int32_t prev_r = cur->r_hi - cur->preceding_r_bg;
        int32_t r_at_1000 = 0;
        unsigned run_n = 1u;
        unsigned total_dips = 0u;
        bool prev_dip = false;
        bool used_low_band = false;
        bool high_qualified = false;
        for (unsigned k = 1u; k < total_avail && k < 32u; ++k) {
            const InfraredDelayedObservation *s =
                &decoder->delayed[(idx + k) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)];
            int32_t sd = delayed_d_hi(s);
            int32_t s_bg = k < decoder->ready_count ? s->preceding_r_bg : decoder->r_bg;
            int32_t sq = k < decoder->ready_count
                ? s->q_excess : (s->q_lo - mul_shr8(s_bg, sd));
            int32_t sq_th = charge_threshold(decoder, sd, s->crossed_floating, true);
            int32_t min_tail_q = (!cur_sat && cur->q_excess <= q_th * 2) ? (sq_th >> 2)
                : ((!cur_sat && cur->q_excess <= q_th * 3) ? (sq_th >> 1) : sq_th);
            if (sq <= min_tail_q) {
                /* A single +15 mV post-TX boost PFM spike or bus stall can dip
                 * one sample inside a continuous decaying self-TX tail: tolerate
                 * at most 1 isolated dip total (never 2, so an alternating 0xAA
                 * reply at sample 0 is never mistaken for a decaying tail). */
                if (!cur_sat && cur->q_excess <= q_th * 3 && !prev_dip &&
                    total_dips == 0u && k + 1u < total_avail) {
                    prev_dip = true;
                    total_dips = 1u;
                    continue;
                }
                break;
            }
            if (sq <= (sq_th >> 1)) {
                used_low_band = true;
            }
            prev_dip = false;
            int32_t sr = s->r_lo - s_bg;
            int32_t sr_hi = s->r_hi - s_bg;
            int32_t sr_th = div_shl8(sq_th, sd > 8 ? sd : 8);
            int32_t max_jump = sr_th > prev_r / 2 ? sr_th : prev_r / 2;
            if (sr > prev_r + max_jump) break;
            if (sr_hi < prev_r) prev_r = sr_hi;
            run_end = s->end_cycle;
            if ((uint32_t)(run_end - run_start) >= 1000u && sr_hi > r_at_1000) {
                r_at_1000 = sr_hi;
            }
            run_n++;
            if (!used_low_band && run_n >= (total_dips ? 4u : 3u) &&
                (uint32_t)(run_end - run_start) >= 1100u) {
                high_qualified = true;
            }
        }
        uint32_t span = (uint32_t)(run_end - run_start);
        if (!cur_sat) {
            unsigned min_run = total_dips ? 4u : 3u;
            if (high_qualified ||
                (run_n >= min_run && span >= 1100u &&
                 (!used_low_band || prev_r * 4 <= init_r * 3))) {
                next_decaying_tail = true;
            }
        } else {
            if (run_n >= 4u && span >= 1650u && r_at_1000 * 2 >= init_r) {
                next_decaying_tail = true;
            }
        }
        }
    }

    int32_t r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
    int32_t q_pwm0 = r_half ? mul_shr8(r_half, cur_d) : 0;
    int32_t q_net0 = cur->q_excess - q_pwm0;
    int32_t q_rem0 = q_th > q_pwm0 ? q_th - q_pwm0 : 256;

    bool strong_byte_tail = decoder->receiving_byte &&
                            ((decoder->byte_peak_q >= Q_SCALE / 3 &&
                              cur->q_excess * 10 < decoder->byte_peak_q) ||
                             (cur->crossed_floating && decoder->byte_peak_q >= Q_SCALE / 4));
    /* Keep weak split-pulse promotion off during the ~50 us neutral-bulk carrier
     * diffusion tail after a floating saturated flash even once emit_hypothesis()
     * clears byte_saturated/receiving_byte at the end of a byte or packet. */
    bool recent_sat_tail = false;
    if (decoder->last_sat_crossing != 0u) {
        if ((uint32_t)(cur->end_cycle - decoder->last_sat_crossing) < 12000u) {
            recent_sat_tail = cur->crossed_floating;
        } else if (!decoder->recovering) {
            decoder->last_sat_crossing = 0u;
        }
    }
    if (cur->q_excess <= q_th && q_net0 > 0 && !decoder->byte_saturated && !strong_byte_tail &&
        !recent_sat_tail && !decoder->pulse.active && !decoder->recovering &&
        !decoder->rearm_recovery) {
        if (q_net0 * 4 >= q_rem0 && total_avail >= 2u) {
            unsigned idx1 = (idx + 1u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u);
            const InfraredDelayedObservation *nxt = &decoder->delayed[idx1];
            int32_t nxt_d = delayed_d_hi(nxt);
            int32_t nxt_q = decoder->ready_count >= 2u
                ? nxt->q_excess
                : (nxt->q_lo - mul_shr8(decoder->r_bg, nxt_d));
            int32_t q_th1 = charge_threshold(decoder, nxt_d, nxt->crossed_floating,
                                             !decoder->receiving_byte);
            int32_t q_pwm1 = r_half ? mul_shr8(r_half, nxt_d) : 0;
            int32_t q_net1 = nxt_q - q_pwm1;
            int32_t q_rem1 = q_th1 > q_pwm1 ? q_th1 - q_pwm1 : 256;
            bool pwm_line = q_pwm0 >= 64 || decoder->r_i_guard > 0;
            /* Correlated PWM requires 1.50x sum; on non-PWM lines, scale the
             * voltage/ripple q_v component by 1.50x while keeping deterministic
             * q_nom uninflated. On active data bits (already locked to the byte's
             * IrDA bit grid), subtracting one half-gap (min_gap/2 = 1 cyc) removes
             * the extra deterministic poll-center loss incurred by summing two
             * q_lo lower bounds instead of one, without weakening START-bit noise
             * rejection or correlated 30..40 mV PFM immunity. */
            int32_t r_cross0 = crossing_rate(decoder, cur->crossed_floating);
            int32_t nom_q8 = !decoder->receiving_byte
                ? (NOMINAL_INPUT_VARIATION * 240) : (NOMINAL_INPUT_VARIATION * 208);
            int32_t q_nom0 = (int32_t)(((int64_t)nom_q8 * r_cross0) >> 16);
            if (q_nom0 > q_rem0) q_nom0 = q_rem0;
            int32_t q_v_part = q_rem0 - q_nom0;
            int32_t q_gap0 = (int32_t)(((uint32_t)r_cross0 * (uint32_t)(decoder->min_gap >> 1)) >> 8);
            int32_t q_nom_pair = (decoder->receiving_byte && q_nom0 > q_gap0)
                ? (q_nom0 - q_gap0) : q_nom0;
            /* Avoid double-subtracting min_gap==2 poll-box overlap in promote_pair:
             * charge_threshold() already removed q_gap_overlap from pulled q_v_base,
             * and q_nom_pair removes q_gap0, so restore q_gap_overlap into q_v_pair. */
            int32_t q_v_pair = q_v_part;
            if (!cur->crossed_floating && decoder->min_gap == 2u && decoder->q_v_allow > 0) {
                int32_t q_ovl = r_cross0 >> 9;
                if (q_ovl > decoder->q_v_allow) q_ovl = decoder->q_v_allow;
                q_v_pair += q_ovl + (q_ovl >> 2);
            }
            int32_t req_clean = (q_nom0 * 5) / 4;
            int32_t req_rss = (q_rem0 * 11) / 8;
            int32_t req_noisy = decoder->min_gap <= 4u ? (q_nom_pair + (q_v_pair * 3) / 2) : req_rss;
            if (req_noisy > req_rss) req_noisy = req_rss;
            int32_t req_sum = pwm_line ? (q_rem0 * 3) / 2
                : (decoder->q_v_allow > 0
                       ? (req_noisy > req_clean ? req_noisy : req_clean)
                       : req_clean);
            /* Promote a true split weak pulse when both samples are sub-threshold,
             * OR when cur is already >= 50% of threshold and nxt sits within 25%
             * above q_th1 (eliminating the block-boundary crack where nxt looks
             * barely above q_th1 against old r_bg, then drops below q_th1 once
             * resolve_prior_block() updates r_bg). Never let a strong flash pull
             * a quiet preceding sample! */
            bool split_pair = nxt_q <= q_th1 ||
                              (q_net0 * 2 >= q_rem0 && nxt_q <= q_th1 + (q_th1 >> 2));
            if (split_pair &&
                q_net1 * 4 >= q_rem1 &&
                q_net0 + q_net1 >= req_sum) {
                /* Verify (cur, nxt) is a localized IrDA-width pulse that drops off
                 * within max pulse width, never a flat or rising 120 Hz flicker /
                 * ambient-offset quiet plateau where cur, nxt, and flank are all equal. */
                bool localized = true;
                if (total_avail >= 3u) {
                    uint32_t pair_start = cur->end_cycle - cur->duration;
                    int32_t pair_sum = q_net0 + q_net1;
                    localized = false;
                    for (unsigned k = 2u; k < total_avail && k < 8u; ++k) {
                        const InfraredDelayedObservation *fl =
                            &decoder->delayed[(idx + k) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)];
                        int32_t fd = delayed_d_hi(fl);
                        int32_t fq = k < decoder->ready_count
                            ? fl->q_excess
                            : (fl->q_lo - mul_shr8(decoder->r_bg, fd));
                        int32_t fq_net = fq - (r_half ? mul_shr8(r_half, fd) : 0);
                        if (fq_net * 3 < pair_sum) {
                            localized = true;
                            break;
                        }
                        if ((uint32_t)(fl->end_cycle - pair_start) > INFRARED_MAX_PULSE_CYCLES + 240u) {
                            break;
                        }
                    }
                }
                promote_pair = localized;
            }
        }
        /* Multi-sample daylight weak pulse integrator (3..8 consecutive sub-threshold
         * positive floating samples totaling <= 768 cyc on low-PWM lines). */
        if (!promote_pair && cur->crossed_floating && cur_d <= 160 &&
            decoder->r_i_allow == 0 && decoder->r_i_guard == 0 && total_avail >= 4u) {
            uint32_t run_start = cur->end_cycle - cur->duration;
            int32_t sum_q = 0;
            unsigned run_n = 0;
            for (unsigned k = 0; k < total_avail && k < 8u; ++k) {
                const InfraredDelayedObservation *s =
                    &decoder->delayed[(idx + k) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)];
                int32_t sd = delayed_d_hi(s);
                int32_t sq = k < decoder->ready_count
                    ? s->q_excess
                    : (s->q_lo - mul_shr8(decoder->r_bg, sd));
                int32_t sq_th = charge_threshold(decoder, sd, s->crossed_floating,
                                                 !decoder->receiving_byte);
                if (sq <= 0 || sq > sq_th) break;
                if ((uint32_t)(s->end_cycle - run_start) > INFRARED_MAX_PULSE_CYCLES + 160u) {
                    break;
                }
                sum_q += sq;
                run_n++;
            }
            if (run_n >= 3u && run_n < total_avail) {
                const InfraredDelayedObservation *flank =
                    &decoder->delayed[(idx + run_n) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)];
                int32_t fq = run_n < decoder->ready_count
                    ? flank->q_excess
                    : (flank->q_lo - mul_shr8(decoder->r_bg, delayed_d_hi(flank)));
                if (fq <= 0 && sum_q >= (q_th * 13) / 8) {
                    promote_pair = true;
                }
            }
        }
    }

    decoder->delayed_head = (idx + 1u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u);
    decoder->ready_count--;
    return decode_observation_active(decoder, cur, q_th, promote_pair, next_decaying_tail, byte);
}

static inline void floating_thresh_params(const InfraredDecoder *decoder, bool start_bit,
                                          int32_t *q_base_out, int32_t *r_eff_i_out,
                                          int32_t *r_half_out)
{
    int32_t r_cross = crossing_rate(decoder, true);
    int32_t r_eff_i = (decoder->r_i_allow >> 1) + (decoder->r_i_allow >> 3) + decoder->r_i_guard;
    if (!decoder->cal_floating && decoder->noise_d_ref == decoder->cal_d_ref) {
        r_eff_i += (decoder->r_i_allow >> 3);
    }
    int32_t q_v_eff = decoder->q_v_allow + (decoder->q_v_allow >> 2);
    int32_t nom_q8 = start_bit ? (NOMINAL_INPUT_VARIATION * 240) : (NOMINAL_INPUT_VARIATION * 208);
    int32_t q_nom = __builtin_expect((uint32_t)r_cross < (1u << 21), 1)
        ? (int32_t)(((uint32_t)nom_q8 * (uint32_t)r_cross) >> 16)
        : (int32_t)(((int64_t)nom_q8 * r_cross) >> 16);
    *q_base_out = q_v_eff + q_nom;
    *r_eff_i_out = r_eff_i;
    *r_half_out = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
}

/* Compact dedicated fast batch drain for floating daylight/bright quiet
 * observations (crossed_floating && !pulse/recovering/rearm/squelch, both with
 * and without residual r_i_allow): hoists threshold terms out of the loop. */
static bool __attribute__((noinline)) INFRARED_FAST_CODE
drain_floating_quiet_batch(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    bool receiving = decoder->receiving_byte;
    int32_t q_base, r_eff_i, r_half;
    floating_thresh_params(decoder, !receiving, &q_base, &r_eff_i, &r_half);
    bool skip_subthresh = decoder->byte_saturated || (receiving && decoder->byte_peak_q >= Q_SCALE / 4);
    uint32_t stop_end = receiving
        ? (decoder->start_latest + 9u * MAXIMUM_BIT_CYCLES + INFRARED_RELEASE_LEAD_CYCLES)
        : 0u;
    bool closed_hyps = false;
    bool qw_cool = decoder->qw_cooldown_active && !decoder->fast_noise_pending;
    bool safe_ri = (uint32_t)(r_eff_i + (1 << 20)) <= ((1u << 21) - 1u);
    bool safe_rh = (uint32_t)(r_half + (1 << 20)) <= ((1u << 21) - 1u);
    unsigned head = decoder->delayed_head;
    unsigned ready = decoder->ready_count;
    unsigned drained = 0u;

    while (ready > 0u) {
        InfraredDelayedObservation *cur = &decoder->delayed[head];
        if (__builtin_expect(!cur->crossed_floating, 0)) {
            break;
        }
        int32_t q_ex = cur->q_excess;
        uint16_t dur = cur->duration;
        if (q_ex > 0) {
            int32_t cur_d = (int32_t)dur - TRAIL_CYCLES;
            if (cur_d < 8) cur_d = 8;
            int32_t q_th = q_base;
            if (r_eff_i) {
                q_th += (__builtin_expect(safe_ri && cur_d < 2048, 1))
                    ? ((r_eff_i * cur_d) >> 8)
                    : (int32_t)(((int64_t)r_eff_i * cur_d) >> 8);
            }
            if (q_th < 256) q_th = 256;
            if (q_th > Q_SCALE) q_th = Q_SCALE;
            if (__builtin_expect(q_ex > q_th, 0)) {
                break;
            }
            if (!skip_subthresh) {
                if (r_half == 0) {
                    bool pair_cand = q_ex * 4 >= q_th;
                    bool dl_cand = !pair_cand && cur_d <= 160;
                    if (pair_cand || dl_cand) {
                        if (!(ready >= 2u &&
                              decoder->delayed[(head + 1u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)].q_excess <= 0) &&
                            !(dl_cand && ready >= 3u &&
                              decoder->delayed[(head + 2u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)].q_excess <= 0)) {
                            break;
                        }
                    }
                } else {
                    int32_t q_pwm0 = (__builtin_expect(safe_rh && cur_d < 2048, 1))
                        ? ((r_half * cur_d) >> 8)
                        : (int32_t)(((int64_t)r_half * cur_d) >> 8);
                    int32_t q_net0 = q_ex - q_pwm0;
                    int32_t q_rem0 = q_th > q_pwm0 ? q_th - q_pwm0 : 256;
                    if (q_net0 > 0 && q_net0 * 4 >= q_rem0) {
                        if (!(ready >= 2u &&
                              decoder->delayed[(head + 1u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)].q_excess <= 0)) {
                            break;
                        }
                    }
                }
            }
        }
        uint32_t crossing = cur->end_cycle;
        uint32_t release = crossing - dur;
        head = (head + 1u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u);
        ready--;
        drained++;
        if (!receiving) {
            if (__builtin_expect(cur->preceding_r_bg == decoder->r_bg, 1)) {
                if (__builtin_expect(!(qw_cool && (int32_t)(release - decoder->qw_next_cycle) < 0), 0)) {
                    track_quiet_noise(decoder, cur, release);
                    if (__builtin_expect(decoder->quiet_window_samples == 0u, 0)) {
                        floating_thresh_params(decoder, true, &q_base, &r_eff_i, &r_half);
                        qw_cool = decoder->qw_cooldown_active && !decoder->fast_noise_pending;
                        safe_ri = (uint32_t)(r_eff_i + (1 << 20)) <= ((1u << 21) - 1u);
                        safe_rh = (uint32_t)(r_half + (1 << 20)) <= ((1u << 21) - 1u);
                    }
                }
            } else {
                reset_quiet_window(decoder);
            }
        } else if (__builtin_expect(!closed_hyps, 0)) {
            reset_quiet_window(decoder);
            for (unsigned hi = 0; hi < decoder->hyp_count; ++hi) {
                decoder->hyps[hi].last_bit_closed = true;
            }
            closed_hyps = true;
        }
        if (__builtin_expect(dur >= INFRARED_MIN_PULSE_CYCLES, 0)) {
            uint32_t qb = crossing - INFRARED_MIN_PULSE_CYCLES - INFRARED_INPUT_JITTER_CYCLES;
            uint32_t from_rel = release - INFRARED_RELEASE_LEAD_CYCLES;
            if (later(from_rel, qb)) qb = from_rel;
            decoder->quiet_bound = qb;
            decoder->quiet_ready = true;
        }
        if (receiving && __builtin_expect(later(release, stop_end), 0)) {
            int32_t ld = (int32_t)dur - TRAIL_CYCLES;
            decoder->delayed_head = head;
            decoder->ready_count = ready;
            decoder->processed_cycle = crossing;
            decoder->quiet_d_est = (uint16_t)(ld > 8 ? ld : 8);
            decoder->consecutive_lit = 0;
            decoder->framing_errors = 0;
            decoder->non_irda_in_mark = false;
            decoder->pulse.peak_r = 0;
            decoder->previous_r_excess = 0;
            const InfraredByteHypothesis *best = select_best_hypothesis(decoder);
            return emit_hypothesis(decoder, best, crossing, true, byte);
        }
    }
    if (drained > 0u) {
        const InfraredDelayedObservation *last =
            &decoder->delayed[(head - 1u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)];
        int32_t ld = (int32_t)last->duration - TRAIL_CYCLES;
        decoder->delayed_head = head;
        decoder->ready_count = ready;
        decoder->processed_cycle = last->end_cycle;
        decoder->quiet_d_est = (uint16_t)(ld > 8 ? ld : 8);
        decoder->consecutive_lit = 0;
        decoder->framing_errors = 0;
        decoder->non_irda_in_mark = false;
        decoder->pulse.peak_r = 0;
        decoder->previous_r_excess = 0;
    }
    return false;
}

static bool __attribute__((noinline)) INFRARED_FAST_CODE
drain_ready_observations(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    /* Fast batch drain for consecutive quiet observations (both idle and
     * between 0-bit flashes inside an active byte): kept out-of-line so it gets
     * its own Xtensa register window with minimal stack spills. */
    if (__builtin_expect(!decoder->pulse.active &&
                         !decoder->recovering &&
                         !decoder->rearm_recovery &&
                         !decoder->non_irda_squelch, 1)) {
        if (__builtin_expect(decoder->delayed[decoder->delayed_head].crossed_floating, 0)) {
            if (drain_floating_quiet_batch(decoder, byte)) {
                return true;
            }
            if (decoder->ready_count == 0u) {
                return false;
            }
        }
        bool receiving = decoder->receiving_byte;
        bool byte_sat = decoder->byte_saturated;
        uint32_t stop_end = receiving
            ? (decoder->start_latest + 9u * MAXIMUM_BIT_CYCLES + INFRARED_RELEASE_LEAD_CYCLES)
            : 0u;
        bool closed_hyps = false;
        int32_t r_bg = decoder->r_bg;
        int32_t r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
        bool no_pwm = (decoder->r_i_allow == 0 && decoder->r_i_guard == 0);
        int32_t q_th_flt = no_pwm ? charge_threshold(decoder, 240, true, !receiving) : 0;
        bool qw_cool = decoder->qw_cooldown_active && !decoder->fast_noise_pending;
        uint32_t qw_next = decoder->qw_next_cycle;
        unsigned head = decoder->delayed_head;
        unsigned ready = decoder->ready_count;
        uint32_t last_cross = decoder->processed_cycle;
        uint16_t last_d = decoder->quiet_d_est;
        bool drained_any = false;
        while (ready > 0u) {
            InfraredDelayedObservation *cur = &decoder->delayed[head];
            int32_t cur_d = delayed_d_hi(cur);
            int32_t q_th = (no_pwm && cur->crossed_floating)
                ? q_th_flt
                : charge_threshold(decoder, cur_d, cur->crossed_floating, !receiving);
            int32_t q_ex = cur->q_excess;
            if (__builtin_expect(q_ex > q_th, 0)) {
                break;
            }
            if (!byte_sat && q_ex > 0) {
                bool need_slow = false;
                if (no_pwm) {
                    bool pair_cand = q_ex * 4 >= q_th;
                    bool dl_cand = !pair_cand && cur->crossed_floating && cur_d <= 160;
                    if (pair_cand || dl_cand) {
                        if (ready >= 2u &&
                            decoder->delayed[(head + 1u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)].q_excess <= 0) {
                            need_slow = false;
                        } else if (dl_cand && ready >= 3u &&
                                   decoder->delayed[(head + 2u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u)].q_excess <= 0) {
                            need_slow = false;
                        } else {
                            need_slow = true;
                        }
                    }
                } else {
                    int32_t q_pwm0 = mul_shr8(r_half, cur_d);
                    int32_t q_net0 = q_ex - q_pwm0;
                    int32_t q_rem0 = q_th > q_pwm0 ? q_th - q_pwm0 : 256;
                    if (q_net0 > 0 && q_net0 * 4 >= q_rem0) {
                        need_slow = true;
                    }
                }
                if (__builtin_expect(need_slow, 0)) {
                    break;
                }
            }
            uint32_t crossing = cur->end_cycle;
            uint16_t dur = cur->duration;
            uint32_t release = crossing - dur;
            head = (head + 1u) & (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u);
            ready--;
            last_cross = crossing;
            last_d = (uint16_t)cur_d;
            drained_any = true;
            if (!receiving) {
                if (__builtin_expect(cur->preceding_r_bg == r_bg, 1)) {
                    if (__builtin_expect(!(qw_cool && (int32_t)(release - qw_next) < 0), 0)) {
                        track_quiet_noise(decoder, cur, release);
                        if (__builtin_expect(decoder->quiet_window_samples == 0u, 0)) {
                            r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
                            no_pwm = (decoder->r_i_allow == 0 && decoder->r_i_guard == 0);
                            if (no_pwm) q_th_flt = charge_threshold(decoder, 240, true, true);
                            qw_cool = decoder->qw_cooldown_active && !decoder->fast_noise_pending;
                            qw_next = decoder->qw_next_cycle;
                        }
                    }
                } else {
                    reset_quiet_window(decoder);
                }
            } else if (!closed_hyps) {
                reset_quiet_window(decoder);
                for (unsigned hi = 0; hi < decoder->hyp_count; ++hi) {
                    decoder->hyps[hi].last_bit_closed = true;
                }
                closed_hyps = true;
            }
            if (dur >= INFRARED_MIN_PULSE_CYCLES) {
                uint32_t qb = crossing - INFRARED_MIN_PULSE_CYCLES - INFRARED_INPUT_JITTER_CYCLES;
                uint32_t from_rel = release - INFRARED_RELEASE_LEAD_CYCLES;
                if (later(from_rel, qb)) qb = from_rel;
                decoder->quiet_bound = qb;
                decoder->quiet_ready = true;
            }
            if (receiving && later(release, stop_end)) {
                decoder->delayed_head = head;
                decoder->ready_count = ready;
                decoder->processed_cycle = last_cross;
                decoder->quiet_d_est = last_d;
                decoder->consecutive_lit = 0;
                decoder->framing_errors = 0;
                decoder->non_irda_in_mark = false;
                decoder->pulse.peak_r = 0;
                decoder->previous_r_excess = 0;
                const InfraredByteHypothesis *best = select_best_hypothesis(decoder);
                return emit_hypothesis(decoder, best, crossing, cur->crossed_floating, byte);
            }
        }
        if (drained_any) {
            decoder->delayed_head = head;
            decoder->ready_count = ready;
            decoder->processed_cycle = last_cross;
            decoder->quiet_d_est = last_d;
            decoder->consecutive_lit = 0;
            decoder->framing_errors = 0;
            decoder->non_irda_in_mark = false;
            decoder->pulse.peak_r = 0;
            decoder->previous_r_excess = 0;
        }
        if (ready == 0u) {
            return false;
        }
    }

    unsigned idx = decoder->delayed_head;
    InfraredDelayedObservation *cur = &decoder->delayed[idx];
    int32_t q_th = charge_threshold(decoder, delayed_d_hi(cur), cur->crossed_floating, !decoder->receiving_byte);
    return drain_ready_observation_slow(decoder, idx, cur, q_th, byte);
}

/* Zero-spill dedicated fast batch enqueue for clean floating-crossing daylight
 * observations (flags == 0 && floating_cycles == 0 && dur < 512 && gap <= 4):
 * uses R_SCALE_DIV[] lookup with zero divisions, zero multiplies on quiet
 * samples, and minimal live registers so GCC emits zero stack spills. */
/* Zero-spill dedicated fast batch enqueue for clean floating-crossing daylight
 * observations (flags == 0 && floating_cycles == 0 && dur < 512 && gap <= 4):
 * exploits strict monotonicity of R_SCALE_DIV[d] so the inner loop tracks only
 * 4 integer extrema (max_d_hi, min_d_hi, max_d_dark, max2_d_dark) with zero
 * ring masks, zero multiplies, zero divisions, and zero register spills. */
static unsigned __attribute__((noinline)) INFRARED_FAST_CODE
enqueue_floating_batch(InfraredDecoder *decoder, const InfraredObservation *obs, unsigned count)
{
    uint8_t min_g = decoder->min_gap;
    if (__builtin_expect(min_g < 2u || min_g > 4u || count == 0u, 0)) {
        return 0u;
    }
    unsigned cur_cnt = decoder->current_count;
    unsigned max_cur = (INFRARED_LOOKAHEAD_OBSERVATIONS - 2u) > decoder->prior_count
        ? (INFRARED_LOOKAHEAD_OBSERVATIONS - 2u) - decoder->prior_count : 0u;
    if (__builtin_expect(cur_cnt >= max_cur, 0)) {
        return 0u;
    }
    unsigned avail = max_cur - cur_cnt;
    unsigned tail = (decoder->delayed_head + decoder->prior_count + cur_cnt) &
                    (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u);
    unsigned to_wrap = INFRARED_LOOKAHEAD_OBSERVATIONS - tail;
    unsigned limit = count;
    if (limit > avail) limit = avail;
    if (limit > to_wrap) limit = to_wrap;

    uint32_t bstart = cur_cnt ? decoder->block_start : (obs[0].end_cycle - obs[0].duration);
    uint32_t b_end = bstart + LOOKAHEAD_BLOCK_CYCLES;
    const InfraredObservation *o = obs;
    const InfraredObservation *end_o = obs + limit;
    InfraredDelayedObservation *dst = &decoder->delayed[tail];
    const uint32_t *lut = R_SCALE_DIV;
    uint32_t max_d_hi = 0u;
    uint32_t min_d_hi = 1024u;
    uint32_t max_d_dark = 0u;
    uint32_t max2_d_dark = 0u;
    bool need_rotate = false;
    uint32_t rot_release = 0u;

    if (__builtin_expect(min_g == 2u, 1)) {
        /* Zero-spill register-resident hot loop for unstalled floating daylight
         * samples (gap == 2 -> d_dark = d_hi - 1, d_hi - gap = d_hi - 2): only
         * 3 integer extrema (max_d_hi, max2_d_hi, min_d_hi) live in registers. */
        uint32_t max2_d_hi = 0u;
        for (; o < end_o; ++o, ++dst) {
            uint16_t dur = o->duration;
            if (__builtin_expect((o->flags | o->floating_cycles) != 0u ||
                                 o->sample_gap_cycles != 2u ||
                                 (uint32_t)(dur - 12u) >= 500u, 0)) {
                break;
            }
            uint32_t end_c = o->end_cycle;
            uint32_t release = end_c - dur;
            if ((int32_t)(release - b_end) >= 0) {
                need_rotate = true;
                rot_release = release;
                break;
            }
            uint32_t d_hi = (uint32_t)dur - TRAIL_CYCLES;
            const uint32_t *lp = lut + d_hi;
            dst->end_cycle = end_c;
            dst->duration = dur;
            dst->flags = 0u;
            dst->crossed_floating = true;
            dst->q_lo = Q_SCALE;
            dst->r_lo = (int32_t)lp[0];
            dst->r_dark = (int32_t)lp[-1];
            dst->r_hi = (int32_t)lp[-2];

            if (d_hi < min_d_hi) min_d_hi = d_hi;
            if (d_hi > max_d_hi) {
                max2_d_hi = max_d_hi;
                max_d_hi = d_hi;
            } else if (d_hi > max2_d_hi) {
                max2_d_hi = d_hi;
            }
        }
        if (max_d_hi > 0u) max_d_dark = max_d_hi - 1u;
        if (max2_d_hi > 0u) max2_d_dark = max2_d_hi - 1u;
    } else {
        uint32_t gap_span = (uint32_t)(4u - min_g);
        for (; o < end_o; ++o, ++dst) {
            uint16_t dur = o->duration;
            uint8_t gap = o->sample_gap_cycles;
            if (__builtin_expect((o->flags | o->floating_cycles) != 0u ||
                                 (uint32_t)(dur - 12u) >= 500u ||
                                 (uint32_t)(gap - min_g) > gap_span, 0)) {
                break;
            }
            uint32_t end_c = o->end_cycle;
            uint32_t release = end_c - dur;
            if ((int32_t)(release - b_end) >= 0) {
                need_rotate = true;
                rot_release = release;
                break;
            }
            uint32_t d_hi = (uint32_t)dur - TRAIL_CYCLES;
            uint32_t d_dark = d_hi - (gap >> 1);

            dst->end_cycle = end_c;
            dst->duration = dur;
            dst->flags = 0u;
            dst->crossed_floating = true;
            dst->q_lo = Q_SCALE;
            dst->r_lo = (int32_t)lut[d_hi];
            dst->r_dark = (int32_t)lut[d_dark];
            dst->r_hi = (int32_t)lut[d_hi - gap];

            if (d_hi > max_d_hi) max_d_hi = d_hi;
            if (d_hi < min_d_hi) min_d_hi = d_hi;
            if (d_dark > max_d_dark) {
                max2_d_dark = max_d_dark;
                max_d_dark = d_dark;
            } else if (d_dark > max2_d_dark) {
                max2_d_dark = d_dark;
            }
        }
    }

    unsigned n = (unsigned)(o - obs);
    if (n > 0u) {
        decoder->current_count = cur_cnt + n;
        decoder->block_start = bstart;
        decoder->previous_end = obs[n - 1u].end_cycle;
        int32_t b_min_lo = (int32_t)R_SCALE_DIV[max_d_hi];
        int32_t b_max_lo = (int32_t)R_SCALE_DIV[min_d_hi];
        int32_t b_min_hi = (int32_t)R_SCALE_DIV[max_d_dark];
        if (b_min_lo < decoder->cur_min_lo) decoder->cur_min_lo = b_min_lo;
        if (b_max_lo > decoder->cur_max_lo) decoder->cur_max_lo = b_max_lo;
        if (b_min_hi < decoder->cur_min_hi) {
            decoder->cur_min2_hi = decoder->cur_min_hi;
            decoder->cur_min_hi = b_min_hi;
        } else if (b_min_hi < decoder->cur_min2_hi) {
            decoder->cur_min2_hi = b_min_hi;
        }
        if (max2_d_dark > 0u) {
            int32_t b_min2_hi = (int32_t)R_SCALE_DIV[max2_d_dark];
            if (b_min2_hi < decoder->cur_min_hi) {
                decoder->cur_min2_hi = decoder->cur_min_hi;
                decoder->cur_min_hi = b_min2_hi;
            } else if (b_min2_hi < decoder->cur_min2_hi) {
                decoder->cur_min2_hi = b_min2_hi;
            }
        }
        /* Since min_g >= 2 and gap <= 4 <= min_g + 2, every enqueued sample is clean. */
        if (b_min_hi < decoder->cur_min_clean) decoder->cur_min_clean = b_min_hi;
        if ((int32_t)max_d_hi > decoder->cur_max_d) {
            decoder->cur_max_d = (int32_t)max_d_hi;
            decoder->cur_max_d_floating = true;
        }
        if (!decoder->cur_has_sat) {
            int32_t q_ex_est = Q_SCALE - mul_shr8(decoder->r_bg, (int32_t)min_d_hi);
            if (q_ex_est >= (Q_SCALE * 5) / 6 ||
                (min_d_hi <= 240u && q_ex_est >= (Q_SCALE * 3) / 4) ||
                (min_d_hi <= 100u && q_ex_est >= Q_SCALE / 2)) {
                decoder->cur_has_sat = true;
            }
        }
    }
    if (need_rotate && decoder->current_count > 0u) {
        rotate_blocks(decoder, rot_release);
    }
    return n;
}

bool INFRARED_FAST_CODE infrared_decoder_consume(InfraredDecoder *decoder,
                                                 const InfraredObservation *observations,
                                                 unsigned count, unsigned *consumed,
                                                 InfraredDecodedByte *byte)
{
    unsigned index = 0;
    bool all_fast_floating = count > 0u;
    while (index < count || decoder->ready_count) {
        if (decoder->ready_count) {
            if (__builtin_expect(!decoder->pulse.active &&
                                 !decoder->recovering &&
                                 !decoder->rearm_recovery &&
                                 !decoder->non_irda_squelch &&
                                 decoder->delayed[decoder->delayed_head].crossed_floating, 0)) {
                if (drain_floating_quiet_batch(decoder, byte)) {
                    decoder->last_batch_fast_floating = all_fast_floating && index > 0u;
                    *consumed = index;
                    return true;
                }
                if (decoder->ready_count == 0u) {
                    continue;
                }
            }
            if (drain_ready_observations(decoder, byte)) {
                decoder->last_batch_fast_floating = all_fast_floating && index > 0u;
                *consumed = index;
                return true;
            }
            continue;
        }

        if (__builtin_expect(decoder->background_ready && !decoder->direct_pulled &&
                             (observations[index].flags | observations[index].floating_cycles) == 0u, 0)) {
            unsigned n_fast = enqueue_floating_batch(decoder, observations + index, count - index);
            if (n_fast > 0u || decoder->ready_count) {
                index += n_fast;
                continue;
            }
        }

        all_fast_floating = false;
        const InfraredObservation *obs = &observations[index++];
        uint8_t flags = obs->flags;

        if (__builtin_expect(flags != 0u, 0)) {
            if (flags & INFRARED_ERROR_ACQUISITION_GAP) {
                *consumed = index;
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
            }
            if (flags & INFRARED_ERROR_OVERRUN) {
                *consumed = index;
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_OVERRUN, byte);
            }
            if (flags & INFRARED_OBSERVATION_RECONFIGURE) {
                /* In charge/rate space, r_pd, r_bg, q_v_allow, and r_i_allow are
                 * invariant to floating_blocks: keep the lookahead ring and framing
                 * intact so live floating_blocks adjustments drop ZERO bytes! */
                decoder->framing_errors = 0;
                if (obs->floating_cycles > 0u) {
                    decoder->direct_pulled = false;
                }
            }
            if (flags & INFRARED_OBSERVATION_REARM) {
                infrared_decoder_rearm(decoder);
                decoder->rearm_noise_holdoff = true;
                decoder->rearm_noise_until = obs->end_cycle + 36000u;
            }
        }

        uint16_t dur = obs->duration;
        if (__builtin_expect((uint32_t)(dur - 1u) >= INFRARED_MAX_OBSERVATION_CYCLES, 0)) {
            *consumed = index;
            return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
        }

        uint16_t flt = obs->floating_cycles;
        if (__builtin_expect(flt > 0u &&
                             (!decoder->floating_minimum || flt < decoder->floating_minimum), 0)) {
            decoder->floating_minimum = flt;
        }

        uint8_t gap = obs->sample_gap_cycles;
        if (__builtin_expect(gap >= 2u &&
                             (!decoder->min_gap || gap < decoder->min_gap), 0)) {
            decoder->min_gap = gap;
        }

        ObsMetrics m = obs_to_charge_rate(decoder, obs);
        uint32_t end_c = obs->end_cycle;
        decoder->previous_end = end_c;

        if (__builtin_expect(!decoder->background_ready, 0)) {
            acquire_background(decoder, obs, &m);
            continue;
        }

        uint32_t release = end_c - dur;
        unsigned queued = decoder->prior_count + decoder->current_count;
        if (decoder->current_count &&
            ((uint32_t)(release - decoder->block_start) >= LOOKAHEAD_BLOCK_CYCLES ||
             queued >= INFRARED_LOOKAHEAD_OBSERVATIONS - 2u)) {
            rotate_blocks(decoder, release);
        }
        if (__builtin_expect(decoder->ready_count + decoder->prior_count + decoder->current_count >=
                             INFRARED_LOOKAHEAD_OBSERVATIONS - 1u, 0)) {
            resolve_prior_block(decoder);
        }

        unsigned tail = (decoder->delayed_head + decoder->ready_count +
                         decoder->prior_count + decoder->current_count) &
                        (INFRARED_LOOKAHEAD_OBSERVATIONS - 1u);
        InfraredDelayedObservation *dst = &decoder->delayed[tail];
        dst->end_cycle = end_c;
        dst->duration = dur;
        dst->flags = flags;
        dst->crossed_floating = m.crossed_floating;
        dst->q_lo = m.q_lo;
        dst->r_lo = m.r_lo;
        dst->r_dark = m.r_dark;
        dst->r_hi = m.r_hi;
        if (decoder->current_count == 0u) {
            decoder->block_start = release;
        }
        decoder->current_count++;
        if (m.r_lo < decoder->cur_min_lo) decoder->cur_min_lo = m.r_lo;
        if (m.r_dark < decoder->cur_min_hi) {
            decoder->cur_min2_hi = decoder->cur_min_hi;
            decoder->cur_min_hi = m.r_dark;
        } else if (m.r_dark < decoder->cur_min2_hi) {
            decoder->cur_min2_hi = m.r_dark;
        }
        uint8_t clean_gap_max = decoder->min_gap ? (uint8_t)(decoder->min_gap + 2u) : 4u;
        if ((gap <= clean_gap_max || m.deadzone) &&
            m.r_dark < decoder->cur_min_clean) {
            decoder->cur_min_clean = m.r_dark;
        }
        if (m.r_lo > decoder->cur_max_lo) decoder->cur_max_lo = m.r_lo;
        if (m.d_hi > decoder->cur_max_d) {
            decoder->cur_max_d = m.d_hi;
            decoder->cur_max_d_floating = m.crossed_floating;
        }
        if (!decoder->cur_has_sat) {
            int32_t q_ex_est = m.q_lo - mul_shr8(decoder->r_bg, m.d_hi);
            if (q_ex_est >= (Q_SCALE * 5) / 6 ||
                (m.d_hi <= 240 && q_ex_est >= (Q_SCALE * 3) / 4) ||
                (m.crossed_floating && m.d_hi <= 100 && q_ex_est >= Q_SCALE / 2)) {
                decoder->cur_has_sat = true;
            }
        }
    }

    decoder->last_batch_fast_floating = all_fast_floating && index > 0u;
    *consumed = index;
    return false;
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
