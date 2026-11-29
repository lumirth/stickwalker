#include "ir_physics.h"

const uint32_t IR_R_SCALE_DIV[IR_R_SCALE_DIV_LEN] = {
    0u, 16777216u, 8388608u, 5592405u, 4194304u, 3355443u, 2796202u, 2396745u, 2097152u, 1864135u, 1677721u, 1525201u, 1398101u, 1290555u, 1198372u, 1118481u,
    1048576u, 986895u, 932067u, 883011u, 838860u, 798915u, 762600u, 729444u, 699050u, 671088u, 645277u, 621378u, 599186u, 578524u, 559240u, 541200u,
    524288u, 508400u, 493447u, 479349u, 466033u, 453438u, 441505u, 430185u, 419430u, 409200u, 399457u, 390167u, 381300u, 372827u, 364722u, 356962u,
    349525u, 342392u, 335544u, 328965u, 322638u, 316551u, 310689u, 305040u, 299593u, 294337u, 289262u, 284359u, 279620u, 275036u, 270600u, 266305u,
    262144u, 258111u, 254200u, 250406u, 246723u, 243148u, 239674u, 236298u, 233016u, 229824u, 226719u, 223696u, 220752u, 217885u, 215092u, 212369u,
    209715u, 207126u, 204600u, 202135u, 199728u, 197379u, 195083u, 192841u, 190650u, 188508u, 186413u, 184365u, 182361u, 180400u, 178481u, 176602u,
    174762u, 172960u, 171196u, 169466u, 167772u, 166111u, 164482u, 162885u, 161319u, 159783u, 158275u, 156796u, 155344u, 153919u, 152520u, 151146u,
    149796u, 148470u, 147168u, 145888u, 144631u, 143395u, 142179u, 140985u, 139810u, 138654u, 137518u, 136400u, 135300u, 134217u, 133152u, 132104u,
    131072u, 130055u, 129055u, 128070u, 127100u, 126144u, 125203u, 124275u, 123361u, 122461u, 121574u, 120699u, 119837u, 118987u, 118149u, 117323u,
    116508u, 115704u, 114912u, 114130u, 113359u, 112598u, 111848u, 111107u, 110376u, 109655u, 108942u, 108240u, 107546u, 106861u, 106184u, 105517u,
    104857u, 104206u, 103563u, 102927u, 102300u, 101680u, 101067u, 100462u, 99864u, 99273u, 98689u, 98112u, 97541u, 96978u, 96420u, 95869u,
    95325u, 94786u, 94254u, 93727u, 93206u, 92691u, 92182u, 91678u, 91180u, 90687u, 90200u, 89717u, 89240u, 88768u, 88301u, 87838u,
    87381u, 86928u, 86480u, 86037u, 85598u, 85163u, 84733u, 84307u, 83886u, 83468u, 83055u, 82646u, 82241u, 81840u, 81442u, 81049u,
    80659u, 80273u, 79891u, 79512u, 79137u, 78766u, 78398u, 78033u, 77672u, 77314u, 76959u, 76608u, 76260u, 75915u, 75573u, 75234u,
    74898u, 74565u, 74235u, 73908u, 73584u, 73262u, 72944u, 72628u, 72315u, 72005u, 71697u, 71392u, 71089u, 70789u, 70492u, 70197u,
    69905u, 69615u, 69327u, 69042u, 68759u, 68478u, 68200u, 67923u, 67650u, 67378u, 67108u, 66841u, 66576u, 66313u, 66052u, 65793u,
    65536u, 65280u, 65027u, 64776u, 64527u, 64280u, 64035u, 63791u, 63550u, 63310u, 63072u, 62836u, 62601u, 62368u, 62137u, 61908u,
    61680u, 61455u, 61230u, 61008u, 60787u, 60567u, 60349u, 60133u, 59918u, 59705u, 59493u, 59283u, 59074u, 58867u, 58661u, 58457u,
    58254u, 58052u, 57852u, 57653u, 57456u, 57260u, 57065u, 56871u, 56679u, 56488u, 56299u, 56111u, 55924u, 55738u, 55553u, 55370u,
    55188u, 55007u, 54827u, 54648u, 54471u, 54295u, 54120u, 53946u, 53773u, 53601u, 53430u, 53261u, 53092u, 52924u, 52758u, 52593u,
    52428u, 52265u, 52103u, 51941u, 51781u, 51622u, 51463u, 51306u, 51150u, 50994u, 50840u, 50686u, 50533u, 50382u, 50231u, 50081u,
    49932u, 49784u, 49636u, 49490u, 49344u, 49200u, 49056u, 48913u, 48770u, 48629u, 48489u, 48349u, 48210u, 48072u, 47934u, 47798u,
    47662u, 47527u, 47393u, 47259u, 47127u, 46995u, 46863u, 46733u, 46603u, 46474u, 46345u, 46218u, 46091u, 45964u, 45839u, 45714u,
    45590u, 45466u, 45343u, 45221u, 45100u, 44979u, 44858u, 44739u, 44620u, 44501u, 44384u, 44267u, 44150u, 44034u, 43919u, 43804u,
    43690u, 43577u, 43464u, 43351u, 43240u, 43129u, 43018u, 42908u, 42799u, 42690u, 42581u, 42473u, 42366u, 42259u, 42153u, 42048u,
    41943u, 41838u, 41734u, 41630u, 41527u, 41425u, 41323u, 41221u, 41120u, 41020u, 40920u, 40820u, 40721u, 40622u, 40524u, 40427u,
    40329u, 40233u, 40136u, 40041u, 39945u, 39850u, 39756u, 39662u, 39568u, 39475u, 39383u, 39290u, 39199u, 39107u, 39016u, 38926u,
    38836u, 38746u, 38657u, 38568u, 38479u, 38391u, 38304u, 38216u, 38130u, 38043u, 37957u, 37871u, 37786u, 37701u, 37617u, 37532u,
    37449u, 37365u, 37282u, 37200u, 37117u, 37035u, 36954u, 36873u, 36792u, 36711u, 36631u, 36551u, 36472u, 36393u, 36314u, 36235u,
    36157u, 36080u, 36002u, 35925u, 35848u, 35772u, 35696u, 35620u, 35544u, 35469u, 35394u, 35320u, 35246u, 35172u, 35098u, 35025u,
    34952u, 34879u, 34807u, 34735u, 34663u, 34592u, 34521u, 34450u, 34379u, 34309u, 34239u, 34169u, 34100u, 34030u, 33961u, 33893u,
    33825u, 33756u, 33689u, 33621u, 33554u, 33487u, 33420u, 33354u, 33288u, 33222u, 33156u, 33091u, 33026u, 32961u, 32896u, 32832u,
    32768u, 32704u, 32640u, 32577u, 32513u, 32451u, 32388u, 32326u, 32263u, 32201u, 32140u, 32078u, 32017u, 31956u, 31895u, 31835u,
    31775u, 31714u, 31655u, 31595u, 31536u, 31476u, 31418u, 31359u, 31300u, 31242u, 31184u, 31126u, 31068u, 31011u, 30954u, 30897u,
    30840u, 30783u, 30727u, 30671u, 30615u, 30559u, 30504u, 30448u, 30393u, 30338u, 30283u, 30229u, 30174u, 30120u, 30066u, 30012u,
    29959u, 29905u, 29852u, 29799u, 29746u, 29694u, 29641u, 29589u, 29537u, 29485u, 29433u, 29382u, 29330u, 29279u, 29228u, 29177u,
    29127u, 29076u, 29026u, 28976u, 28926u, 28876u, 28826u, 28777u, 28728u, 28679u, 28630u, 28581u, 28532u, 28484u, 28435u, 28387u,
    28339u, 28292u, 28244u, 28197u, 28149u, 28102u, 28055u, 28008u, 27962u, 27915u, 27869u, 27822u, 27776u, 27730u, 27685u, 27639u,
    27594u, 27548u, 27503u, 27458u, 27413u, 27369u, 27324u, 27280u, 27235u, 27191u, 27147u, 27103u, 27060u, 27016u, 26973u, 26929u,
    26886u, 26843u, 26800u, 26757u, 26715u, 26672u, 26630u, 26588u, 26546u, 26504u, 26462u, 26420u, 26379u, 26337u, 26296u, 26255u,
};

int32_t INFRARED_FAST_CODE
ir_charge_threshold_at(const InfraredDecoder *decoder, int32_t d_hi,
                       int32_t r_bg_eff, bool crossed_floating, bool start_bit)
{
    int32_t r_cross = ir_crossing_rate_at(decoder, r_bg_eff, crossed_floating);
    int32_t r_eff_i = (decoder->r_i_allow >> 1) + (decoder->r_i_allow >> 3) + decoder->r_i_guard;
    if (crossed_floating && !decoder->cal_floating &&
        decoder->noise_d_ref == decoder->cal_d_ref) {
        r_eff_i += (decoder->r_i_allow >> 3);
    }
    int32_t q_v_base = ir_effective_q_v(decoder);
    if (!crossed_floating && !decoder->cal_floating && q_v_base > 0 &&
        decoder->win.quiet_d_est > 0u && decoder->win.quiet_d_est < decoder->noise_d_ref) {
        uint32_t ratio_q12 = ((uint32_t)decoder->win.quiet_d_est * decoder->noise_d_inv_q16) >> 4;
        int32_t scaled = (int32_t)(((uint32_t)q_v_base * ratio_q12) >> 12);
        int32_t floor_qv = (q_v_base * 3) >> 2;
        q_v_base = scaled > floor_qv ? scaled : floor_qv;
    }
    /* Extreme-value headroom: 1.56x on START (covers >5 sigma tails over 10s FAR
     * and cross-capture residual bootstrap) and 1.25x on grid-locked data bits. */
    int32_t q_v_eff = start_bit
        ? (q_v_base + (q_v_base >> 1) + (q_v_base >> 4))
        : (q_v_base + (q_v_base >> 2));
    int32_t q_noise = q_v_eff + (r_eff_i ? ir_mul_shr8(r_eff_i, d_hi) : 0);
    int32_t q_nom;
    if (decoder->min_gap >= 7u) {
        /* Legacy 8-cycle capture fixtures retain their 8-cycle poll box. */
        int32_t nom_q8 = start_bit
            ? (IR_NOMINAL_INPUT_VARIATION * 240)
            : (IR_NOMINAL_INPUT_VARIATION * 208);
        q_nom = __builtin_expect((uint32_t)r_cross < (1u << 21), 1)
            ? (int32_t)(((uint32_t)nom_q8 * (uint32_t)r_cross) >> 16)
            : (int32_t)(((int64_t)nom_q8 * r_cross) >> 16);
        if (!start_bit && !crossed_floating) {
            int32_t q_off = (int32_t)(((int64_t)r_cross * (int64_t)((decoder->min_gap >> 1) - 2u)) >> 8);
            if (q_off > (q_nom >> 1)) q_off = q_nom >> 1;
            q_nom -= q_off;
        }
    } else {
        /* Current 2-cycle .S poll loops: separate poll-box quantization (3.25 / 2.75 cyc,
         * covering clean gap <= min_g + 2) from fixed comparator margin (~1.0% / 0.8% of
         * swing) so fast 30 kOhm pads are not penalized 3x by the legacy 8-cycle model. */
        int32_t poll_q8 = start_bit ? 832 : 704;
        int32_t q_box = __builtin_expect((uint32_t)r_cross < (1u << 21), 1)
            ? (int32_t)(((uint32_t)poll_q8 * (uint32_t)r_cross) >> 16)
            : (int32_t)(((int64_t)poll_q8 * r_cross) >> 16);
        q_nom = q_box + (start_bit ? 640 : 512);
    }
    int32_t thresh = q_noise + q_nom;
    int32_t min_th = start_bit ? IR_MIN_START_CHARGE_THRESHOLD : IR_MIN_CHARGE_THRESHOLD;
    if (thresh < min_th) thresh = min_th;
    if (thresh > IR_Q_SCALE) thresh = IR_Q_SCALE;
    return thresh;
}

void ir_sort_i32(int32_t *a, unsigned n)
{
    for (unsigned i = 1u; i < n; ++i) {
        int32_t key = a[i];
        unsigned j = i;
        while (j > 0u && a[j - 1u] > key) {
            a[j] = a[j - 1u];
            --j;
        }
        a[j] = key;
    }
}

static int32_t ir_estimate_local_alpha_q8(const InfraredObservation *observations,
                                          unsigned count, uint8_t max_gap, int64_t min_var)
{
    int64_t var = 0, cov = 0;
    for (unsigned i = 1u; i < count; ++i) {
        const InfraredObservation *a = &observations[i - 1u];
        const InfraredObservation *b = &observations[i];
        if (a->flags || b->flags || !a->floating_cycles || !b->floating_cycles ||
            (max_gap && (a->sample_gap_cycles > max_gap || b->sample_gap_cycles > max_gap)) ||
            a->duration <= a->floating_cycles + 8u ||
            b->duration <= b->floating_cycles + 8u ||
            a->duration > INFRARED_MAX_OBSERVATION_CYCLES ||
            b->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
            continue;
        }
        int32_t df = (int32_t)b->floating_cycles - (int32_t)a->floating_cycles;
        int32_t dp = ((int32_t)b->duration - (int32_t)b->floating_cycles) -
                     ((int32_t)a->duration - (int32_t)a->floating_cycles);
        int32_t adf = df < 0 ? -df : df;
        int32_t adp = dp < 0 ? -dp : dp;
        if (adf < 1 || adf > 120 || adp > 80) continue;
        if (max_gap && (adf < 6 || adp > adf + 4)) continue;
        var += (int64_t)df * df;
        cov += (int64_t)df * (-dp);
    }
    return (var >= min_var && cov > 0) ? ir_clamp_i32((int32_t)((cov * 256) / var), 0, 240) : 0;
}

void ir_calibrate_r_pd(InfraredDecoder *decoder,
                       const InfraredObservation *observations, unsigned count)
{
    int32_t d_samp[64], f_samp[64];
    unsigned ns = 0, flt_pos = 0;
    decoder->win.r_pd_provisional = false;

    if (decoder->probe_dur > 0u) {
        for (unsigned i = 0; i < count && ns < 12u; ++i) {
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
        decoder->r_pd = IR_R_SCALE / 120;
        decoder->win.r_pd_provisional = true;
        return;
    }

    for (unsigned i = 1u; i < ns; ++i) {
        int32_t kd = d_samp[i], kf = f_samp[i];
        unsigned j = i;
        while (j > 0u && d_samp[j - 1u] > kd) {
            d_samp[j] = d_samp[j - 1u];
            f_samp[j] = f_samp[j - 1u];
            --j;
        }
        d_samp[j] = kd;
        f_samp[j] = kf;
    }
    unsigned mid = ns / 2u;
    int32_t d_cal = d_samp[mid] - IR_TRAIL_CYCLES;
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
        int32_t d_probe = (int32_t)decoder->probe_dur - IR_TRAIL_CYCLES;
        if (d_probe < 16) d_probe = 16;
        int32_t f_probe = (int32_t)decoder->probe_flt;

        if (decoder->direct_pulled) {
            decoder->r_pd = ir_clamp_i32(IR_R_SCALE / d_cal, IR_MIN_R_PD, IR_MAX_R_PD);
        } else if (f_probe == 0) {
            int32_t f_eff = (flt_pos * 2u >= ns && f_cal > 0) ? f_cal : d_cal;
            if (d_cal > d_probe + 8 && f_eff >= 16) {
                int64_t num = (int64_t)IR_R_SCALE * (d_cal - d_probe);
                int64_t den = (int64_t)f_eff * d_probe;
                int32_t r_pd = (int32_t)((num + den / 2) / den);
                decoder->r_pd = ir_clamp_i32(r_pd, IR_MIN_R_PD, IR_MAX_R_PD);
            } else {
                /* Small startup lever arm (bright daylight floating startup):
                 * keep a conservative provisional r_pd and refine immediately
                 * on the first quiet pulled observation if ambient drops. */
                decoder->r_pd = ir_clamp_i32(IR_R_SCALE / 360, IR_MIN_R_PD, IR_MAX_R_PD);
                decoder->win.r_pd_provisional = true;
            }
        } else if (flt_pos * 2u >= ns && f_cal > 0) {
            int32_t p_cal = d_cal > f_cal ? d_cal - f_cal : 0;
            int32_t p_probe = d_probe > f_probe ? d_probe - f_probe : 0;
            int32_t df = f_cal - f_probe;
            int32_t alpha_q8 = df >= 16 ? ir_clamp_i32(((p_probe - p_cal) * 256 + df / 2) / df, 0, 240) : 0;
            int32_t denom = p_cal + ((alpha_q8 * f_cal) >> 8);
            if (denom < 16) denom = 16;
            decoder->r_pd = ir_clamp_i32((int32_t)(((int64_t)(256 - alpha_q8) * (IR_R_SCALE / 256)) / denom),
                                         IR_MIN_R_PD, IR_MAX_R_PD);
        } else if (d_cal > d_probe + 8) {
            decoder->r_pd = ir_clamp_i32(IR_R_SCALE / d_probe - IR_R_SCALE / d_cal, IR_MIN_R_PD, IR_MAX_R_PD);
        } else {
            decoder->r_pd = ir_clamp_i32(IR_R_SCALE / 360, IR_MIN_R_PD, IR_MAX_R_PD);
            decoder->win.r_pd_provisional = true;
        }
        /* Universal physical law I_amb >= 0: if probe and startup straddled a
         * bright->dark optical edge, r_pd is overestimated and predicts negative
         * ambient light on dark chunks. Clamp against the quietest chunk median. */
        if (!decoder->direct_pulled && !decoder->win.r_pd_provisional && count >= 64u) {
            int32_t p_off_max = 0;
            unsigned nchunks = count / 32u;
            unsigned cstep = nchunks > 32u ? nchunks / 32u : 1u;
            for (unsigned ci = 0; ci < nchunks; ci += cstep) {
                int32_t pb[32];
                unsigned np = 0u;
                unsigned base_i = ci * 32u;
                for (unsigned k = 0; k < 32u && base_i + k < count; ++k) {
                    const InfraredObservation *o = &observations[base_i + k];
                    if (o->flags || o->floating_cycles == 0u ||
                        o->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                        continue;
                    }
                    int32_t dh = (int32_t)o->duration - IR_TRAIL_CYCLES;
                    int32_t ph = dh - (int32_t)o->floating_cycles - ((int32_t)o->sample_gap_cycles >> 1);
                    if (ph >= 16) pb[np++] = ph;
                }
                if (np >= 16u) {
                    ir_sort_i32(pb, np);
                    if (pb[np / 2u] > p_off_max) p_off_max = pb[np / 2u];
                }
            }
            if (p_off_max >= 24 &&
                (int64_t)decoder->r_pd * p_off_max > ((int64_t)IR_Q_SCALE << 8) + ((int64_t)IR_Q_SCALE << 2)) {
                decoder->r_pd = ir_clamp_i32(IR_R_SCALE / p_off_max, IR_MIN_R_PD, IR_MAX_R_PD);
            }
            /* Nonlinear pull-down (linear-RC / triode) tangent correction: -dp/df
             * directly measures I_amb / (I_amb + I_pd(V_sw)) at the switch voltage. */
            if (flt_pos * 2u >= ns && f_cal > 0) {
                int32_t alpha_q8 = ir_estimate_local_alpha_q8(observations, count, 5u, 2400);
                if (alpha_q8 >= 48) {
                    int32_t p_cal = d_cal > f_cal ? d_cal - f_cal : 16;
                    int32_t denom = p_cal + ((alpha_q8 * f_cal) >> 8);
                    if (denom < 16) denom = 16;
                    int32_t r_loc = ir_clamp_i32(
                        (int32_t)(((int64_t)(256 - alpha_q8) * (IR_R_SCALE / 256)) / denom),
                        IR_MIN_R_PD, IR_MAX_R_PD);
                    int32_t r_lo_cap = decoder->r_pd >> 1;
                    if (r_lo_cap < IR_MIN_R_PD) r_lo_cap = IR_MIN_R_PD;
                    if (r_loc < decoder->r_pd) {
                        decoder->r_pd = r_loc > r_lo_cap ? r_loc : r_lo_cap;
                    }
                }
            }
        }
        return;
    }

    /* Legacy probe-less pre-recorded fixtures. */
    if (flt_pos * 2u < ns) {
        decoder->direct_pulled = true;
        decoder->r_pd = ir_clamp_i32(IR_R_SCALE / d_cal, IR_MIN_R_PD, IR_MAX_R_PD);
        return;
    }
    int32_t alpha_q8 = ir_estimate_local_alpha_q8(observations, count, 0u, 800);
    int32_t p_cal = d_cal > f_cal ? d_cal - f_cal : 16;
    int32_t denom = p_cal + ((alpha_q8 * f_cal) >> 8);
    if (denom < 16) denom = 16;
    decoder->r_pd = ir_clamp_i32((int32_t)(((int64_t)(256 - alpha_q8) * (IR_R_SCALE / 256)) / denom),
                                 IR_MIN_R_PD, IR_MAX_R_PD);
}

bool ir_refine_provisional_r_pd(InfraredDecoder *decoder, int32_t p_quiet, int32_t d_quiet)
{
    if (!decoder->win.r_pd_provisional) return false;
    if (decoder->direct_pulled && d_quiet >= 24) {
        decoder->r_pd = ir_clamp_i32(IR_R_SCALE / d_quiet, IR_MIN_R_PD, IR_MAX_R_PD);
        decoder->win.r_pd_provisional = false;
        return true;
    }
    /* Physical non-negativity bound: I_amb >= 0 implies r_pd * p_quiet <= Q_SCALE. */
    if (p_quiet >= 24 && ((int64_t)decoder->r_pd * p_quiet) > ((int64_t)IR_Q_SCALE << 8)) {
        int32_t bound = (int32_t)(((int64_t)IR_R_SCALE * 7) / ((int64_t)p_quiet * 8));
        decoder->r_pd = ir_clamp_i32(bound, IR_MIN_R_PD, IR_MAX_R_PD);
        return true;
    }
    return false;
}
