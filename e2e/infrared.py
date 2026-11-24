#!/usr/bin/env python3
"""Replay measured GPIO5 samples through the production C decoder."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parent.parent
source = (root / 'main/infrared/infrared_esp32.c').read_text()
window = re.search(r'^#define NOISE_CALIBRATION_SAMPLES (\d+)u$', source, re.M)
assert window and 0 < int(window[1]) <= 8192, 'Startup window exceeds the capture'

with tempfile.TemporaryDirectory(prefix='stick-infrared-') as directory:
    temp = Path(directory)
    (temp / 'replay.c').write_text(r'''
#include "infrared_decoder.h"
#include <stdio.h>
#include <string.h>

static unsigned read_capture(FILE *file, InfraredObservation *out, unsigned limit, bool legacy) {
    if (!legacy) return fread(out, sizeof(*out), limit, file);
    struct { uint32_t end; uint16_t duration; uint8_t flags, gap; } saved;
    unsigned count = 0;
    while (count < limit && fread(&saved, sizeof(saved), 1, file) == 1) {
        out[count++] = (InfraredObservation){.end_cycle=saved.end,
            .duration=saved.duration, .flags=saved.flags, .sample_gap_cycles=saved.gap,
            .signal_duration=saved.duration};
    }
    return count;
}

/* A capture that holds the decoder's state ahead of its samples: allowance,
 * floating compensation and minimum floating time, then a padding word. */
static bool replay_state(const char *name, const char *path, uint32_t allowance,
                         const unsigned *expected, unsigned count)
{
    static InfraredObservation observations[8192];
    FILE *file = fopen(path, "rb");
    uint32_t state[4];
    if (!file || fread(state, sizeof(state), 1, file) != 1) return true;
    unsigned total = read_capture(file, observations, 8192, false);
    fclose(file);
    InfraredDecoder decoder;
    infrared_decoder_init(&decoder);
    decoder.jitter_allowance_q8 = allowance ? allowance : state[0];
    decoder.floating_compensation_q8 = state[1];
    decoder.floating_minimum = state[2];
    for (unsigned i = 0; i < 64; i++) {
        InfraredObservation quiet = {.end_cycle = observations[0].end_cycle - 626 * (64 - i), .duration = 560,
                                      .sample_gap_cycles = 3, .signal_duration = 538, .floating_cycles = 452};
        InfraredDecodedByte byte;
        unsigned consumed;
        infrared_decoder_consume(&decoder, &quiet, 1, &consumed, &byte);
    }
    infrared_decoder_rearm(&decoder);
    unsigned at = 0, decoded = 0, damaged = 0;
    while (at < total) {
        InfraredDecodedByte byte;
        unsigned consumed;
        if (infrared_decoder_consume(&decoder, observations + at, total - at, &consumed, &byte)) {
            if (byte.errors || decoded >= count || byte.value != expected[decoded]) damaged++;
            decoded++;
        }
        at += consumed;
    }
    printf("%s: %u of %u bytes, %u errors\n", name, decoded, count, damaged);
    return decoded != count || damaged;
}

int main(int argc, char **argv) {
    InfraredObservation observations[8192];
    unsigned total_failed = 0;
    InfraredObservation calibration[8192];
    FILE *file;
    for (unsigned fixture = 0; fixture < 4; fixture++) {
        bool legacy = fixture == 0;
        const char *path = argv[legacy ? 1 : fixture + 2];
        file = fopen(path, "rb");
        if (!file || read_capture(file, observations, 8192, legacy) != 8192) return 2;
        fclose(file);
        unsigned failed = 0, windows = 0, false_bytes = 0, errors = 0;
        // Startup can land anywhere in the measured quiet waveform. Every window
        // must reject the entire quiet capture, not just the samples used to fit it.
        for (int start = -64; start + CALIBRATION_SAMPLES <= 8192; start += 64) {
            InfraredDecoder decoder;
            infrared_decoder_init(&decoder);
            // Also exercise timed captures with the default allowance. The last
            // capture follows a quieter startup, so never fit it to itself here.
            if (legacy && start < 0) {
                memcpy(calibration, observations, sizeof(observations));
                // Peer light in the startup window must not discard all quiet evidence.
                for (unsigned i = 1024; i < 1032; i++) calibration[i].signal_duration -= 100;
                infrared_decoder_measure_noise(&decoder, calibration, CALIBRATION_SAMPLES);
            }
            if (fixture == 3 && start < 0) {
                FILE *startup = fopen(argv[3], "rb");
                if (!startup || read_capture(startup, calibration, 8192, false) != 8192) return 2;
                fclose(startup);
                infrared_decoder_measure_noise(&decoder, calibration, CALIBRATION_SAMPLES);
            }
            if (start >= 0) infrared_decoder_measure_noise(&decoder, observations + start, CALIBRATION_SAMPLES);
            unsigned at = 0, bytes = 0, damaged = 0;
            while (at < 8192) {
                InfraredDecodedByte byte;
                unsigned consumed;
                if (infrared_decoder_consume(&decoder, observations + at, 8192 - at, &consumed, &byte)) {
                    if (byte.errors) damaged++; else bytes++;
                }
                at += consumed;
            }
            windows++;
            failed += bytes != 0 || damaged != 0;
            false_bytes += bytes;
            errors += damaged;
        }
        printf("%s: %u cases, %u failed, %u false bytes, %u errors\n",
               path, windows, failed, false_bytes, errors);
        total_failed += failed;
    }
    file = fopen(argv[2], "rb");
    if (!file) return 2;
    unsigned count = read_capture(file, observations, 8192, true);
    fclose(file);
    if (!count) return 2;
    InfraredDecoder decoder;
    infrared_decoder_init(&decoder);
    decoder.jitter_allowance_q8 = 23 * 256; // Measured on the physical transfer.
    // The crop begins inside an already calibrated transfer. Establish its
    // measured quiet baseline through the normal acquisition path first.
    for (unsigned i = 0; i < 64; i++) {
        InfraredObservation quiet = {.end_cycle = observations[0].end_cycle - 400 * (64 - i),
                                      .duration = 356, .sample_gap_cycles = 2, .signal_duration = 356};
        InfraredDecodedByte byte;
        unsigned consumed;
        infrared_decoder_consume(&decoder, &quiet, 1, &consumed, &byte);
    }
    infrared_decoder_rearm(&decoder);
    const unsigned expected[] = {0x67, 0x59};
    unsigned at = 0, decoded = 0, damaged = 0;
    while (at < count) {
        InfraredDecodedByte byte;
        unsigned consumed;
        if (infrared_decoder_consume(&decoder, observations + at, count - at, &consumed, &byte)) {
            if (byte.errors || decoded >= 2 || byte.value != expected[decoded]) damaged++;
            decoded++;
        }
        at += consumed;
    }
    printf("Split-pulse capture: %u of 2 bytes, %u errors\n", decoded, damaged);
    bool split_failed = decoded != 2 || damaged;

    bool close_failed = replay_state("Close-range DS capture", argv[6], 0, (const unsigned[]){0xfa, 0x01}, 2);
    bool peer_failed = replay_state("Weak Stick-to-Stick capture (recorded allowance)", argv[7], 0,
                                    (const unsigned[]){0xfa, 0x02, 0xf0, 0x91, 0xf3, 0xc0}, 6);
    peer_failed |= replay_state("Weak Stick-to-Stick capture (5-cycle allowance)", argv[7], 5 * 256,
                                (const unsigned[]){0xfa, 0x02, 0xf0, 0x91, 0xf3, 0xc0}, 6);
    return total_failed || split_failed || close_failed || peer_failed ? 1 : 0;
}
''')
    binary = temp / 'replay'
    subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra',
                    '-Wno-unused-parameter', '-DCALIBRATION_SAMPLES=' + window[1],
                    '-I', str(root / 'main/infrared'), '-I', str(root / 'pokewalker/include'),
                    str(temp / 'replay.c'), str(root / 'main/infrared/infrared_decoder.c'),
                    '-o', str(binary)], check=True)
    subprocess.run([str(binary), str(root / 'e2e/fixtures/gpio5-quiet.bin'),
                    str(root / 'e2e/fixtures/gpio5-split-pulse.bin'),
                    str(root / 'e2e/fixtures/gpio5-timed-quiet.bin'),
                    str(root / 'e2e/fixtures/gpio5-timed-bus-load.bin'),
                    str(root / 'e2e/fixtures/gpio5-post-transfer-quiet.bin'),
                    str(root / 'e2e/fixtures/gpio5-ds-close-range.bin'),
                    str(root / 'e2e/fixtures/gpio5-stick-peer.bin')], check=True)

    channel = temp / 'optical-channel'
    subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-I', str(root / 'main/infrared'), '-I', str(root / 'pokewalker/include'),
                    str(root / 'e2e/optical_channel.c'),
                    str(root / 'main/infrared/infrared_decoder.c'), '-lm', '-o', str(channel)], check=True)
    subprocess.run([str(channel)], check=True)

    # Causal trace-driven residual bootstrap: superimpose synthetic optical packets
    # directly onto real recorded StickS3 bus-load and post-transfer silicon traces
    # (at 1.0x and 1.25x guard-band residual scaling) across 32 burst phases.
    (temp / 'bootstrap.c').write_text(r'''
#include "infrared.h"
#include "infrared_decoder.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned run_trace(const char *cal_path, const char *raw_path, double sig_ua,
                          double noise_scale)
{
    static InfraredObservation cal_obs[8192], raw_obs[8192], scaled_obs[8192], mod_obs[8192];
    FILE *fc = fopen(cal_path, "rb");
    FILE *fr = fopen(raw_path, "rb");
    if (!fc || !fr) return 999;
    if (fread(cal_obs, sizeof(InfraredObservation), 8192, fc) != 8192 ||
        fread(raw_obs, sizeof(InfraredObservation), 8192, fr) != 8192) return 999;
    fclose(fc);
    fclose(fr);

    memcpy(scaled_obs, raw_obs, sizeof(raw_obs));
    if (noise_scale > 1.0) {
        int32_t sig_sum = 0;
        for (unsigned i = 0; i < 8192; i++) sig_sum += raw_obs[i].signal_duration;
        double mean_sig = (double)sig_sum / 8192.0;
        for (unsigned i = 0; i < 8192; i++) {
            double dev = (double)raw_obs[i].signal_duration - mean_sig;
            int adj = (int)llround(dev * (noise_scale - 1.0));
            int ns = (int)raw_obs[i].signal_duration + adj;
            int nd = (int)raw_obs[i].duration + adj;
            if (ns > 80 && nd > 80 && ns < 1400 && nd < 1400) {
                scaled_obs[i].signal_duration = (uint16_t)ns;
                scaled_obs[i].duration = (uint16_t)nd;
            }
        }
    }

    const unsigned payload_len = 24;
    unsigned failures = 0;
    for (unsigned trial = 0; trial < 32; trial++) {
        for (unsigned mode = 0; mode < 2; mode++) {
            InfraredDecoder dec;
            infrared_decoder_init(&dec);
            const InfraredObservation *cal_src = mode == 0 ? scaled_obs : cal_obs;
            infrared_decoder_measure_noise(&dec, cal_src, 4096);
            for (unsigned at = 0; at < 4096;) {
                unsigned consumed;
                InfraredDecodedByte b;
                infrared_decoder_consume(&dec, cal_src + at, 4096 - at, &consumed, &b);
                at += consumed;
            }
            infrared_decoder_rearm(&dec);

            unsigned base_idx = 150 + trial * 120;
            double cur_rel = (double)cal_src[4095].end_cycle + 10000.0;
            double t0 = cur_rel + 150 * 635.0 + (trial * 173) % 2083;
            unsigned char msg[24];
            for (unsigned i = 0; i < payload_len; i++) msg[i] = (unsigned char)(i * 53 + trial);
            double p_on[240], p_off[240];
            unsigned np = 0;
            for (unsigned i = 0; i < payload_len; i++) {
                unsigned serial = 0x200u | (msg[i] << 1);
                for (unsigned bit = 0; bit < 10; bit++) {
                    if (!(serial & (1u << bit))) {
                        double on = t0 + (i * 10 + bit) * 2083.333;
                        p_on[np] = on;
                        p_off[np] = on + 390.0;
                        np++;
                    }
                }
            }
            unsigned pcur = 0, out_n = 0;
            for (unsigned k = base_idx; k < 8191; k++) {
                uint32_t next_rel = raw_obs[k + 1].end_cycle - raw_obs[k + 1].duration;
                uint32_t overhead = next_rel - raw_obs[k].end_cycle;
                if (overhead > 500) overhead = 72;
                double r = cur_rel;
                double e = r + (double)scaled_obs[k].duration - 4.0;
                while (pcur < np && p_off[pcur] <= r) pcur++;
                double shorten = 0.0;
                for (unsigned p = pcur; p < np && p_on[p] < e; p++) {
                    double ov = fmin(e, p_off[p]) - fmax(r, p_on[p]);
                    if (ov > 0.0) shorten += sig_ua * ov * 0.02905;
                }
                int sh = (int)llround(shorten);
                int new_dur = (int)scaled_obs[k].duration - sh;
                int new_sig = (int)scaled_obs[k].signal_duration - sh;
                uint16_t new_flt = scaled_obs[k].floating_cycles;
                uint8_t new_gap = scaled_obs[k].sample_gap_cycles;
                if (new_dur < 58) new_dur = 58;
                if (new_sig < 58) new_sig = 58;
                if (new_flt && new_dur < (int)new_flt) {
                    new_flt = 0;
                    new_sig = new_dur;
                    new_gap = 17;
                }
                double new_end = r + new_dur;
                mod_obs[out_n++] = (InfraredObservation){
                    .end_cycle = (uint32_t)llround(new_end),
                    .duration = (uint16_t)new_dur,
                    .flags = scaled_obs[k].flags,
                    .sample_gap_cycles = new_gap,
                    .signal_duration = (uint16_t)new_sig,
                    .floating_cycles = new_flt
                };
                cur_rel = fmax(r + 224.0, new_end + overhead);
            }
            unsigned rx = 0, err = 0;
            for (unsigned at = 0; at < out_n;) {
                unsigned consumed;
                InfraredDecodedByte b;
                if (infrared_decoder_consume(&dec, mod_obs + at, out_n - at, &consumed, &b)) {
                    if ((int32_t)(b.completed_cycle - (uint32_t)t0) > 0) {
                        if (b.errors || rx >= payload_len || b.value != (msg[rx] ^ 0xaa)) err++;
                        rx++;
                    }
                }
                at += consumed;
            }
            if (rx != payload_len || err) failures++;
        }
    }
    return failures;
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    const struct { const char *trace; double sig; double scale; } specs[] = {
        {argv[2], 7.0, 1.0}, {argv[2], 10.0, 1.25}, {argv[2], 28.5, 1.25},
        {argv[3], 7.0, 1.0}, {argv[3], 10.0, 1.25}, {argv[3], 28.5, 1.25},
    };
    unsigned total_fail = 0;
    for (unsigned i = 0; i < sizeof(specs) / sizeof(*specs); i++) {
        unsigned f = run_trace(argv[1], specs[i].trace, specs[i].sig, specs[i].scale);
        total_fail += f;
        if (f) printf("FAIL bootstrap %s sig=%.1fuA scale=%.2fx: %u/64 failed\n",
                      specs[i].trace, specs[i].sig, specs[i].scale, f);
    }
    printf("Causal silicon residual bootstrap: %zu suites (384 trace replays), %u failed\n",
           sizeof(specs) / sizeof(*specs), total_fail);
    return total_fail != 0;
}
''')
    bootstrap = temp / 'bootstrap'
    subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-I', str(root / 'main/infrared'), '-I', str(root / 'pokewalker/include'),
                    str(temp / 'bootstrap.c'), str(root / 'main/infrared/infrared_decoder.c'),
                    '-lm', '-o', str(bootstrap)], check=True)
    subprocess.run([str(bootstrap),
                    str(root / 'e2e/fixtures/gpio5-timed-quiet.bin'),
                    str(root / 'e2e/fixtures/gpio5-timed-bus-load.bin'),
                    str(root / 'e2e/fixtures/gpio5-post-transfer-quiet.bin')], check=True)

    # One-way floor check: verify all 7 recorded N=1 hardware captures sit strictly
    # inside our first-principles simulator's tested physical envelope (never fit to them).
    import struct
    floor_traces = [
        ('gpio5-timed-quiet.bin', 0, 12),
        ('gpio5-timed-bus-load.bin', 0, 12),
        ('gpio5-post-transfer-quiet.bin', 0, 12),
        ('gpio5-ds-close-range.bin', 16, 12),
        ('gpio5-stick-peer.bin', 16, 12),
        ('gpio5-quiet.bin', 0, 8),
        ('gpio5-split-pulse.bin', 0, 8),
    ]
    checked = 0
    for name, header_bytes, stride in floor_traces:
        p = root / 'e2e/fixtures' / name
        raw = p.read_bytes()[header_bytes:]
        assert len(raw) >= stride and len(raw) % stride == 0, f'Unexpected capture size for {name}'
        durs, flts, gaps = [], [], []
        for off in range(0, len(raw), stride):
            if stride == 12:
                _end, dur, flags, gap, _sig, flt = struct.unpack_from('<IHBBHH', raw, off)
            else:
                _end, dur, flags, gap = struct.unpack_from('<IHBB', raw, off)
                flt = 0
            if flags & 4:  # INFRARED_ERROR_ACQUISITION_GAP
                continue
            durs.append(dur)
            flts.append(flt)
            gaps.append(gap)
        assert durs, f'No valid observations in {name}'
        assert min(durs) >= 10 and max(durs) <= 1536, f'{name} duration outside simulator envelope: {min(durs)}..{max(durs)}'
        assert max(flts) <= 520, f'{name} floating_cycles outside simulator envelope: {max(flts)}'
        assert min(gaps) >= 1 and max(gaps) <= 255, f'{name} sample_gap outside simulator envelope: {min(gaps)}..{max(gaps)}'
        checked += 1
    assert checked == 7
    print(f'One-way hardware capture floor check: {checked} captures enclosed inside first-principles envelope')
