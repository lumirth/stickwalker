// Generate observations directly from the reader's hypotheses. The generator
// knows the true slot origin and never asks the reader to find a test case.
#include "listen.h"
#include "phase.h"
#include "stream.h"
#include <assert.h>
#include <string.h>

enum { G = 249, N = 460 };
static void record(int code[N], const unsigned char *wire, int count, int phase, int period,
                   int width, int pause) {
    for (int i = 0; i < N; i++)
        code[i] = 5;
    for (int j = 0; j < count; j++)
        for (int k = 0; k <= 8; k++) {
            if ((2 * wire[j]) & (1 << k))
                continue;
            int slot = j * 10 + k;
            int t = (100 * G + phase + j * pause) * PHASE_DEN + slot * period;
            // The two response edges can move independently by up to 60 ticks.
            int left = t - (width / 2 + (slot * 13) % 61) * PHASE_DEN;
            int right = t + (width / 2 + (slot * 37) % 61) * PHASE_DEN;
            for (int i = 0; i < N; i++)
                if (left <= i * G * PHASE_DEN && i * G * PHASE_DEN <= right)
                    code[i] = 3;
        }
}

static unsigned collect(Listener *r, const int code[N], int gap, unsigned char *out) {
    listen_begin(r, G, 2, 60);
    unsigned n = 0;
    for (int i = 0; i < N; i++) {
        if (i == gap)
            listen_break(r);
        else
            listen_count(r, code[i]);
        if (r->sealed) {
            assert(n + r->sealed <= 4 && "Do not publish a train twice or create extra characters");
            memcpy(out + n, r->bytes, r->sealed);
            n += r->sealed;
        }
    }
    return n;
}

// The same five runs can describe one character or two. Use eighths
// of a cycle so the alternative clock and open gaps are exact. Widen
// both edges by a quarter cycle to avoid a hit exactly on an edge.
static void shifted(int code[N], const unsigned char *wire, int n, int origin, int motion) {
    for (int i = 0; i < N; i++) {
        code[i] = 5;
        for (int j = 0; j < n; j++)
            for (int k = 0; k <= 8; k++) {
                if ((2 * wire[j]) & (1 << k))
                    continue;
                int slot = origin + 10 * j + k;
                int dt = (i - 100) * 8 * G - slot * 67 * G;
                int trim = slot == -2 ? 8 * motion : 0;
                if (-4 * G - 2 + trim <= dt && dt <= 8 * G + 2 - trim)
                    code[i] = 4;
            }
    }
}

static void check_framing(void) {
    int a[N], b[N];
    shifted(a, (unsigned char[]){0x56}, 1, 0, 0);
    shifted(b, (unsigned char[]){0x59, 0xff}, 2, -2, 62);
    assert(memcmp(a, b, sizeof a) && "The earlier start still reaches the grid at 62 cycles");
    shifted(b, (unsigned char[]){0x59, 0xff}, 2, -2, 63);
    assert(!memcmp(a, b, sizeof a) && "Preserve the invisible start and the second character");
    for (int motion = 62; motion <= 63; motion++) {
        Listener r;
        listen_begin(&r, G, 2, motion);
        for (int i = 0; i < N; i++)
            listen_count(&r, a[i]);
        if (motion == 62)
            assert(r.accepted == 1 && r.bytes[0] == 0x56 && r.single == 62);
        else
            assert(!r.accepted && "Withhold when even the number of characters is ambiguous");
    }
}

void check_listener(void) {
    check_framing();
    int code[N];
    unsigned char out[4];
    Listener r;
    unsigned late = 0, refused = 0;
    for (int b = 0; b < 256; b++)
        for (int phase = 0; phase < G; phase += 31)
            for (int clock = PHASE_MIN; clock <= PHASE_MAX; clock += 18000) {
                unsigned char wire[] = {b, 255 - b};
                for (int width = 280; width <= 540; width += 260) {
                    record(code, wire, 2, phase, clock, width, 0);
                    unsigned n = collect(&r, code, -1, out);
                    if (n) {
                        assert(n == 2 && !memcmp(out, wire, n) &&
                               "Intersect both run endpoints before interpreting a missing pulse");
                        late += r.later;
                    } else {
                        refused++;
                        assert(width < 540 &&
                               "A wide response on complementary bytes must be visible");
                    }
                }
            }
    assert(late && refused && "Distinguish delayed information from unresolved trains");
    // Interrupt reception in the middle. A later triple does not restore
    // the missing evidence or certify a prefix of a longer burst.
    unsigned char wire[] = {255, 0, 255};
    record(code, wire, 3, 0, 1000000, 600, 0);
    assert(collect(&r, code, -1, out) == 3 && !memcmp(out, wire, 3));
    assert(r.needed <= 60 && r.multiple == 124 && "Preserve the broad witness from a triple");
    // Cross an unsigned gate counter wrap during the same train.
    listen_begin(&r, G, 2, 60);
    r.gates = 0u - 170;
    for (int i = 0; i < N; i++)
        listen_count(&r, code[i]);
    assert(r.accepted == 1 && !memcmp(r.bytes, wire, 3) && "Use train-relative cycle times");
    assert(!collect(&r, code, 190, out) && "Invalidate the current train across an observed gap");
    // One microsecond of extra stop time per character is enough to
    // contradict a common clock across this particular dense train.
    record(code, (unsigned char[]){0, 0, 0}, 3, 0, 1000000, 600, 240);
    assert(!collect(&r, code, -1, out) && "Keep the bit clock distinct from a pause between bytes");
    // Equal quantized histories under different physical explanations:
    // a one-count decrease at an otherwise empty data slot can be a
    // real flash or an unrelated excursion of the local threshold.
    record(code, wire, 1, 0, 1000000, 600, 0);
    assert(collect(&r, code, -1, out) == 1 && out[0] == 255);
    int slot = 100 + (6250 + G * 3 / 2) / (G * 3);
    code[slot - 1] = code[slot] = 4;
    assert(collect(&r, code, -1, out) == 1 && out[0] == 254 &&
           "Revisit the no-spurious-hit assumption for threshold changes at a bit slot");
}
