#include <stddef.h>
/* Replay one IR_DUMP file through the production decoder (see e2e/ir_replay.py).
 *
 * With the dump's I line (the decoder state as ir_verify's traffic phase found
 * it) and a decoder of the same layout, the replay is exact: it drains each
 * batch as ir_verify's drain_batch() does and checks the state digest after
 * every batch against the dump's D lines. Without it (an older dump, or a
 * decoder whose state changed shape), it calibrates from the startup readings
 * and rearms, which is close but not the same run.
 *
 * Usage: ir_replay [-t] [-a] FILE
 *   -t   print every scanned reading (R crossing release d q background excess threshold) and
 *        every lattice decided (L t0 period verdict amplitude, slot excesses -1..9)
 *   -a   ignore the dump's decoder state: start from the startup readings, so two
 *        decoders of different layout replay from the same start
 * Output: BYTE lines, then one SUMMARY line whose err= is ir_verify's verdict for
 * the case (0 passes), computed by the same rule as run_silicon_full().
 */
#include "infrared.h"
#include "infrared_decoder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int trace_on;
unsigned long long ir_replay_cost[6];

void ir_replay_trace(const InfraredDecoder *d, const IrReading *r, int32_t bg, int32_t excess)
{
    if (!trace_on) return;
    int32_t floor = d->q_v_allow;
    printf("R %u %u %d %d %d %d %d\n", r->crossing, r->release, (int32_t)(r->crossing - r->release), r->q, bg,
           excess, floor + (floor >> 1));
}

void ir_replay_lattice(const InfraredDecoder *d, uint32_t t0, int32_t period, const int32_t *e,
                       int32_t amp, int verdict)
{
    if (!trace_on) return;
    const IrReading *tr = &d->ring[d->trigger & (INFRARED_READING_RING - 1u)];
    printf("L %u %d verdict=%d amp=%d floor=%d trigger=%u/%u e=", t0, period, verdict, amp, d->slot_allow,
           tr->release, tr->crossing);
    for (int i = 0; i < 11; ++i) printf("%s%d", i ? "," : "", e[i]);
    printf("\n");
}

static uint64_t digest(const InfraredDecoder *d)
{
    const uint8_t *bytes = (const uint8_t *)d;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < INFRARED_DECODER_STATE_BYTES; ++i) h = (h ^ bytes[i]) * 0x100000001b3ull;
    return h;
}

typedef struct { InfraredObservation *v; unsigned n, cap; } ObsVec;

static void obs_push(ObsVec *a, InfraredObservation o)
{
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 4096;
        a->v = realloc(a->v, a->cap * sizeof *a->v);
        if (!a->v) exit(2);
    }
    a->v[a->n++] = o;
}

static int hexval(int c)
{
    return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
}

int main(int argc, char **argv)
{
    int argi = 1, ignore_state = 0;
    for (; argi < argc && argv[argi][0] == '-'; argi++) {
        if (strcmp(argv[argi], "-t") == 0) trace_on = 1;
        else if (strcmp(argv[argi], "-a") == 0) ignore_state = 1;
    }
    if (argi >= argc) { fprintf(stderr, "usage: ir_replay [-t] [-a] FILE\n"); return 2; }
    FILE *f = fopen(argv[argi], "r");
    if (!f) { perror(argv[argi]); return 2; }

    static InfraredDecoder dec;
    ObsVec startup = {0}, batch = {0};
    unsigned blocks = 0, probe_dur = 0, probe_flt = 0, payload_len = 0, prev_t = 0;
    uint8_t payload[1024];
    int have_state = 0, started = 0, exact = 1;
    unsigned batches = 0, diverged_at = 0, decoded = 0, matched_dump = 0, dump_bytes = 0;
    unsigned good = 0, bad = 0;
    /* ir_verify's verdict (run_silicon_full). */
    double traffic_start = 0.0;
    unsigned no_false_only = 0, min_recovery_rx = 0;
    unsigned rx = 0, errors = 0, wrong = 0, rec_good = 0;
    int had_error = 0;
    struct { uint32_t cycle; unsigned value, errors; } *want = NULL;
    unsigned want_n = 0, want_cap = 0;
    char *line = NULL;
    size_t line_cap = 0;
    ssize_t len;

    /* B lines follow the batch that produced them; collect them all first. */
    long data_start = ftell(f);
    while ((len = getline(&line, &line_cap, f)) > 0) {
        unsigned c, v, e;
        if (line[0] == 'B' && sscanf(line + 2, "%u %x %u", &c, &v, &e) == 3) {
            if (want_n == want_cap) {
                want_cap = want_cap ? want_cap * 2 : 256;
                want = realloc(want, want_cap * sizeof *want);
            }
            want[want_n].cycle = c; want[want_n].value = v; want[want_n].errors = e;
            want_n++;
        }
    }
    dump_bytes = want_n;
    fseek(f, data_start, SEEK_SET);

    while ((len = getline(&line, &line_cap, f)) > 0) {
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (prev_t) {
            prev_t = 0;
            for (ssize_t i = 0; i + 1 < len && payload_len < sizeof payload; i += 2) {
                payload[payload_len++] = (uint8_t)(hexval(line[i]) << 4 | hexval(line[i + 1]));
            }
            continue;
        }
        unsigned a, b, c, d, e, g;
        switch (line[0]) {
        case 'C':
            sscanf(line + 2, "blocks=%u probe_dur=%u probe_flt=%u", &blocks, &probe_dur, &probe_flt);
            break;
        case 'S':
            if (sscanf(line + 2, "%u %u %u %u %u", &a, &b, &c, &d, &e) == 5) {
                InfraredObservation o = { .end_cycle = a, .duration = (uint16_t)b, .floating_cycles = (uint16_t)c,
                                          .sample_gap_cycles = (uint8_t)d, .flags = (uint8_t)e,
                                          .floating_blocks = (uint16_t)(c ? blocks : 0) };
                obs_push(&startup, o);
            }
            break;
        case 'T':
            sscanf(line + 2, "%lf", &traffic_start);
            prev_t = 1;
            break;
        case 'V':
            sscanf(line + 2, "%u %u", &no_false_only, &min_recovery_rx);
            break;
        case 'I':
            /* A state from a decoder whose struct has since grown at its end
             * loads, the new fields zero: they start as a fresh decoder's. */
            if (!ignore_state && (size_t)(len - 2) <= 2 * INFRARED_DECODER_STATE_BYTES &&
                (size_t)(len - 2) >= 2 * offsetof(InfraredDecoder, ring) && (len - 2) % 2 == 0) {
                uint8_t *p = (uint8_t *)&dec;
                const size_t n = (size_t)(len - 2) / 2;
                memset(p, 0, INFRARED_DECODER_STATE_BYTES);
                for (size_t i = 0; i < n; ++i) {
                    p[i] = (uint8_t)(hexval(line[2 + 2 * i]) << 4 | hexval(line[3 + 2 * i]));
                }
                have_state = 1;
            } else if (!ignore_state) {
                fprintf(stderr,
                        "%s: logged decoder state is %d bytes; this decoder loads %zu to %zu. "
                        "Log again with the current firmware, or pass -a to start from init.\n",
                        argv[argi], (len - 2) / 2, offsetof(InfraredDecoder, ring),
                        (size_t)INFRARED_DECODER_STATE_BYTES);
                exit(2);
            }
            break;
        case 'O':
            g = blocks;
            if (sscanf(line + 2, "%u %u %u %u %u %u", &a, &b, &c, &d, &e, &g) >= 5) {
                InfraredObservation o = { .end_cycle = a, .duration = (uint16_t)b, .floating_cycles = (uint16_t)c,
                                          .sample_gap_cycles = (uint8_t)d, .flags = (uint8_t)e,
                                          .floating_blocks = (uint16_t)g };
                obs_push(&batch, o);
            }
            break;
        case 'A':
            /* The driver rearms the decoder when it transmits and drops what it
             * had not read: a new receive turn. */
            infrared_decoder_rearm(&dec);
            batch.n = 0;
            printf("TURN\n");
            break;
        case 'D': {
            if (!started) {
                started = 1;
                if (!have_state) {
                    exact = 0;
                    infrared_decoder_init(&dec);
                    infrared_decoder_set_pad_probe(&dec, blocks, (uint16_t)probe_dur, (uint16_t)probe_flt);
                    infrared_decoder_measure_noise(&dec, startup.v, startup.n);
                    infrared_decoder_rearm(&dec);
                }
            }
            /* drain_batch(): set the window when a reconfigure reading is consumed. */
            unsigned pos = 0, consumed;
            while (pos < batch.n) {
                InfraredDecodedByte byte;
                bool got = infrared_decoder_consume(&dec, batch.v + pos, batch.n - pos, &consumed, &byte);
                if (!consumed && !got) break;
                for (unsigned i = pos; i < pos + consumed; ++i) {
                    if (batch.v[i].flags & INFRARED_OBSERVATION_RECONFIGURE) {
                        infrared_decoder_set_window(&dec, batch.v[i].floating_blocks);
                    }
                }
                pos += consumed;
                if (got) {
                    printf("BYTE %u %02x %u\n", byte.completed_cycle, byte.value, byte.errors);
                    if (decoded < want_n && want[decoded].cycle == byte.completed_cycle &&
                        want[decoded].value == byte.value && want[decoded].errors == byte.errors) {
                        matched_dump++;
                    }
                    if (!byte.errors && good + bad < payload_len && byte.value == (payload[good + bad] ^ 0xaau)) good++;
                    else bad++;
                    decoded++;
                    uint32_t ts = (uint32_t)(int64_t)(traffic_start + (traffic_start >= 0 ? 0.5 : -0.5));
                    if ((int32_t)(byte.completed_cycle - ts) < 0) {
                        if (!byte.errors) { wrong++; errors++; }
                    } else if (min_recovery_rx) {
                        if (!byte.errors) {
                            if (payload_len && byte.value == (payload[0] ^ 0xaau)) rec_good++; else wrong++;
                        }
                        rx++;
                    } else {
                        bool mismatch = rx >= payload_len || byte.value != (payload[rx] ^ 0xaau);
                        if (byte.errors || mismatch) errors++;
                        if (byte.errors) had_error = 1;
                        else if (!had_error && mismatch) wrong++;
                        rx++;
                    }
                }
            }
            batch.n = 0;
            batches++;
            unsigned long long want_digest = strtoull(line + 2, NULL, 16);
            if (exact && !diverged_at && digest(&dec) != want_digest) diverged_at = batches;
            break;
        }
        default:
            break;
        }
    }
    if (trace_on) printf("NOISE q999=%d s999=%d pushed=%u\n", dec.noise_q999 >> 6, dec.noise_s999 >> 6, dec.pushed);
    unsigned err = no_false_only ? wrong
                 : min_recovery_rx ? wrong + (min_recovery_rx > rec_good ? min_recovery_rx - rec_good : 0)
                 : errors + (rx > payload_len ? rx - payload_len : payload_len - rx);
    printf("SUMMARY %s err=%u wrong=%u batches=%u diverged_at=%u bytes=%u dump_bytes=%u matched_dump=%u "
           "good=%u/%u bad=%u rule=%s readings=%llu decides=%llu fits=%llu visits=%llu tracked=%llu tracked_fits=%llu\n",
           exact ? (diverged_at ? "diverged" : "exact") : "approximate", err, wrong, batches, diverged_at,
           decoded, dump_bytes, matched_dump, good, payload_len, bad,
           no_false_only ? "no-false-bytes" : min_recovery_rx ? "recovery" : "payload",
           ir_replay_cost[0], ir_replay_cost[1], ir_replay_cost[2], ir_replay_cost[3],
           ir_replay_cost[4], ir_replay_cost[5]);
    return 0;
}
