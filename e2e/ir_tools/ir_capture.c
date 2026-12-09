/* Replay a StickS3 capture fixture through the decoder, as ir_verify section 1 does.
 * Usage: ir_capture [-t] [-l legacy] [-c calfile] [-s start|-1] [-h hdr] [-p pad] FILE */
#include "infrared_decoder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int trace_on;
unsigned long long ir_replay_cost[16];
void ir_replay_trace(const InfraredDecoder *d, const IrReading *r, int32_t bg, int32_t excess)
{ if (trace_on > 1) printf("R %u %u %d q=%d bg=%d x=%d\n", r->release, r->crossing, (int)(r->crossing - r->release), r->q, bg, excess); }
void ir_replay_lattice(const InfraredDecoder *d, uint32_t t0, int32_t period, const int32_t *e, int32_t amp, int verdict)
{ if (!trace_on) return; printf("L floor=%d sfloor=%d t0=%u per=%d v=%d amp=%d e=", d->q_v_allow, d->slot_allow, t0, period, verdict, amp); for (int i = 0; i < 11; ++i) printf("%s%d", i ? "," : "", e[i]); printf("\n"); }
static InfraredObservation *load(const char *p, int legacy, int hdr, unsigned *n)
{
    FILE *f = fopen(p, "rb"); if (!f) { perror(p); exit(2); }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, hdr, SEEK_SET); sz -= hdr;
    unsigned char *raw = malloc(sz); fread(raw, 1, sz, f); fclose(f);
    int stride = legacy ? 8 : 12; *n = sz / stride;
    InfraredObservation *o = calloc(*n, sizeof *o);
    for (unsigned i = 0; i < *n; ++i) {
        unsigned char *c = raw + i * stride;
        uint16_t dur = c[4] | c[5] << 8, sig = legacy ? dur : (c[8] | c[9] << 8), flt = legacy ? 0 : (c[10] | c[11] << 8);
        int fb = 0; if (flt) { int nom = (int)sig + flt - dur; fb = ((nom / 2) + 1 + 9) / 18; if (fb < 1) fb = 1; if (fb > 20) fb = 20; }
        o[i].end_cycle = c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24; o[i].duration = dur; o[i].flags = c[6];
        o[i].sample_gap_cycles = c[7]; o[i].floating_blocks = fb; o[i].floating_cycles = flt;
    }
    if (!legacy) { int prev = 0; for (unsigned i = 0; i < *n; ++i) if (o[i].floating_cycles) { prev = o[i].floating_blocks; break; }
        for (unsigned i = 0; i < *n; ++i) { if (o[i].floating_cycles) prev = o[i].floating_blocks; else o[i].floating_blocks = prev; } }
    free(raw); return o;
}
static void drain(InfraredDecoder *d, const InfraredObservation *o, unsigned n, int print)
{
    unsigned at = 0;
    while (at < n) {
        unsigned c = 0; InfraredDecodedByte b;
        bool got = infrared_decoder_consume(d, o + at, n - at, &c, &b);
        if (got && print) printf("BYTE %02x err=%u at=%u obs=%u\n", b.value, b.errors, b.completed_cycle, at + c);
        if (!c && !got) break;
        at += c;
    }
}
static int far_mode, limit = 0;
static void run_far(const char *p)
{
    FILE *f = fopen(p, "rb"); if (!f) { perror(p); exit(2); }
    uint32_t h[4]; fread(h, 4, 4, f);
    fseek(f, 0, SEEK_END); long sz = ftell(f) - 16; fseek(f, 16, SEEK_SET);
    unsigned n = sz / 12; InfraredObservation *o = calloc(n, sizeof *o);
    for (unsigned i = 0; i < n; ++i) { unsigned char c[12]; fread(c, 1, 12, f);
        o[i].end_cycle = c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24; o[i].duration = c[4] | c[5] << 8; o[i].flags = c[6];
        o[i].sample_gap_cycles = c[7]; o[i].floating_blocks = c[8] | c[9] << 8; o[i].floating_cycles = c[10] | c[11] << 8; }
    static InfraredDecoder d; infrared_decoder_init(&d);
    if (h[1] || h[2]) infrared_decoder_set_pad_probe(&d, h[0], h[1], h[2]);
    unsigned ns = h[3];
    infrared_decoder_measure_noise(&d, o, ns);
    if (h[1] || h[2]) drain(&d, o + (ns > 256 ? ns - 256 : 0), ns > 256 ? 256 : ns, 0);
    else drain(&d, o, ns, 0);
    infrared_decoder_rearm(&d);
    printf("CAL fb=%u r_pd=%d r_bg=%d floor=%d startup=%u traffic=%u\n", h[0], d.r_pd, d.r_bg, d.q_v_allow, ns, n - ns);
    unsigned m = n - ns; if (limit && limit < (int)m) m = limit;
    drain(&d, o + ns, m, 1);
}
int main(int argc, char **argv)
{
    int legacy = 0, hdr = 0, start = -1, pad = -1, quiet = 0, synth = 0; const char *cal = 0;
    int a = 1;
    for (; a < argc - 1; ++a) {
        if (!strcmp(argv[a], "-t")) trace_on++;
        else if (!strcmp(argv[a], "-l")) legacy = 1;
        else if (!strcmp(argv[a], "-c")) cal = argv[++a];
        else if (!strcmp(argv[a], "-s")) start = atoi(argv[++a]);
        else if (!strcmp(argv[a], "-h")) hdr = atoi(argv[++a]);
        else if (!strcmp(argv[a], "-p")) pad = atoi(argv[++a]);
        else if (!strcmp(argv[a], "-z")) synth = 1;
        else if (!strcmp(argv[a], "-f")) far_mode = 1;
        else if (!strcmp(argv[a], "-n")) limit = atoi(argv[++a]);
        else if (!strcmp(argv[a], "-q")) quiet = atoi(argv[++a]);
        else break;
    }
    if (far_mode) { run_far(argv[a]); printf("COST readings=%llu decides=%llu fits=%llu visits=%llu framed=%llu fallback=%llu\n", ir_replay_cost[0], ir_replay_cost[1], ir_replay_cost[2], ir_replay_cost[3], ir_replay_cost[4], ir_replay_cost[5]); return 0; }
    unsigned n; InfraredObservation *o = load(argv[a], legacy, hdr, &n);
    static InfraredDecoder d; infrared_decoder_init(&d);
    if (pad >= 0) infrared_decoder_set_pad_probe(&d, pad, 108, 0);
    if (cal) { unsigned cn; InfraredObservation *co = load(cal, 0, 0, &cn); infrared_decoder_measure_noise(&d, co, 4096); }
    if (start >= 0) infrared_decoder_measure_noise(&d, o + start, 4096);
    if (quiet) { infrared_decoder_measure_noise(&d, o, quiet); drain(&d, o, quiet, 0); infrared_decoder_rearm(&d); printf("CAL r_pd=%d r_bg=%d floor=%d\n", d.r_pd, d.r_bg, d.q_v_allow); o += quiet; n -= quiet; }
    if (synth) { static InfraredObservation z[256]; for (int i = 0; i < 256; ++i) { z[i].end_cycle = o[0].end_cycle - 626u * (256 - i); z[i].duration = 560; z[i].sample_gap_cycles = 3; z[i].floating_blocks = 12; z[i].floating_cycles = 452; }
        infrared_decoder_measure_noise(&d, z, 256); drain(&d, z, 256, 0); infrared_decoder_rearm(&d); printf("CAL r_pd=%d r_bg=%d floor=%d\n", d.r_pd, d.r_bg, d.q_v_allow); }
    drain(&d, o, n, 1);
    printf("SUMMARY n=%u\n", n);
    printf("COST readings=%llu decides=%llu fits=%llu visits=%llu framed=%llu fallback=%llu\n", ir_replay_cost[0], ir_replay_cost[1], ir_replay_cost[2], ir_replay_cost[3], ir_replay_cost[4], ir_replay_cost[5]);
    return 0;
}
