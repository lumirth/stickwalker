#include "placement.h"
#include <assert.h>

// Fixed drive and read bank. Explore free discharge first. If quiet
// clips high, find the latest APB-aligned pull giving <=5 highs.
// Bring the reads earlier without shifting either load transition.
static void ask(Placement *p) {
    int g = p->setting.period;
    p->index = (p->low + p->high) / 2;
    if (p->question == FIND_PULL) {
        // Move most of a long pull to the front. Keep at least 11
        // cycles on the final slope and room for the packed loop.
        int onset = 3 * p->index;
        int early = (g - 63 - onset) / 3 * 3;
        p->setting.early = p->split && early >= 12 ? early : 0;
        p->setting.pull = onset + p->setting.early;
    } else if (p->question == MOVE_READS)
        p->setting.read = p->index;
    p->count = 0;
}
void locate(Placement *p, int g) {
    assert(g >= 201 && g <= 339 && !(g % 3));
    *p = (Placement){.setting = {g, 0, g - 52, 0, 0, 0}};
}
static void center(Placement *p, int q) {
    p->high = p->setting.read;
    p->low = p->setting.pull + 7;
    // Earlier reads give more highs.
    if (q >= 5 || p->high - p->low <= 1) {
        p->ready = q > 0 && q < 9;
        p->failed = !p->ready;
        return;
    }
    p->question = MOVE_READS;
    if (q && p->setting.read - (5 - q) >= p->low) {
        p->setting.read -= 5 - q;
        p->index = p->setting.read;
        p->count = 0;
    } else
        ask(p);
}
static void search_up(Placement *p, int extra) {
    // Leave the electrical actions alone. A shallow slope can traverse
    // several consecutive reads on a small disturbance.
    p->setting.extra = extra;
    p->low = p->setting.up + 7 + 4 * extra;
    p->high = p->setting.period - 52 - 5 * extra;
    ask(p);
}
void answer(Placement *p, int q) {
    assert(!p->ready && !p->failed);
    int h = (1030 + p->setting.period / 2) / p->setting.period;
    if (++p->count == 3)
        p->previous = q;
    if (p->count == 4)
        p->first = q;
    if (p->count == 3 + h)
        p->neighbor = q > p->previous ? q : p->previous;
    if (p->count != 4 + h)
        return;
    if (p->first > q)
        q = p->first;
    // The other pair costs no new gates. At G=249 the two members
    // of a single pair always see the same parity.
    bool varies = !p->one_phase && p->neighbor != q;
    if (p->question == FREE_DISCHARGE && q > 5) {
        p->question = FIND_PULL;
        p->low = p->split ? 13 : 9;
        p->high = (p->setting.period - 59) / 3 + 1;
        ask(p);
    } else if (p->question == FIND_PULL) {
        if (q <= 5)
            p->low = p->index;
        else
            p->high = p->index;
        if (p->low + 1 < p->high) {
            ask(p);
            return;
        }
        if (p->low == (p->split ? 13 : 9)) {
            p->failed = true;
            return;
        }
        if (p->index != p->low) {
            ask(p);
            return;
        }
        if (p->tune && q >= 2 && p->setting.early >= 36) {
            // Same dose, different order. Later load attenuates more of the
            // background. A new high identifies a nearby count transition.
            p->initial = q;
            p->spread = varies;
            p->question = LATE_ONLY;
            p->probe = p->setting.early;
            p->setting.early = 0;
            p->setting.pull -= p->probe;
            p->count = 0;
        } else
            center(p, q);
    } else if (p->question >= LATE_ONLY) {
        if (p->question == LATE_ONLY)
            p->stable = !varies && q == p->initial + 1;
        if (p->question == LATE_ONLY && p->stable) {
            p->setting.early = p->probe - 12;
            p->setting.pull += p->setting.early;
            p->count = 0;
            p->question = MOVE_TWELVE;
            return;
        }
        p->spread |= varies;
        if (p->stable && p->spread) {
            p->setting.pull -= p->setting.early;
            p->setting.early = 0;
            center(p, p->initial + 1);
        } else if (p->question == MOVE_TWELVE && q == p->initial + 1) {
            // Step away from the new edge before keeping it.
            p->setting.early -= 12;
            p->setting.pull -= 12;
            p->count = 0;
            p->question = MOVE_AGAIN;
        } else if (p->question == MOVE_AGAIN && q == p->initial + 1) {
            center(p, q);
        } else {
            p->setting.pull += p->probe - p->setting.early;
            p->setting.early = p->probe;
            center(p, p->initial);
        }
    } else if (p->question == MOVE_READS) {
        if (p->setting.up)
            p->spread |= varies;
        // With unit spacing, n highs place the last high at read+n-1.
        // A clipped word leaves a one-sided bound. Use it only while
        // the two quiet estimates agree, and verify any predicted move.
        if (p->assist == UP_WORD && !varies && !p->setting.extra && q != 5) {
            int target = p->index + q - 5;
            if (q && q < 9 && target > p->low && target < p->high) {
                p->low = target - 1;
                p->high = target + 1;
            } else if (q < 5)
                p->high = q ? p->index : p->index - 4;
            else
                p->low = q < 9 ? p->index : p->index + 4;
        } else if (q < 5)
            p->high = p->index;
        else
            p->low = p->index;
        if (q == 5 || p->low + 1 >= p->high) {
            if (p->assist && !p->setting.up && !p->setting.pull && q == 5 &&
                p->setting.read < 100) {
                p->fallback = p->setting.read;
                // Last bus edge at or before the last quiet high.
                int edge = (p->fallback + 4) / 3 * 3;
                int lead = p->assist == UP_LAST_EDGE ? 0 : p->assist == UP_ONE_TICK ? 1 : 2;
                p->setting.up = edge - 3 * lead;
                search_up(p, p->bank == WIDE_BANK ? 3 : 0);
                return;
            }
            if (p->setting.up && !p->setting.extra && p->spread && p->bank == AUTO_BANK) {
                search_up(p, 3);
                return;
            }
            if (p->setting.up && (q < 3 || q > 7 || p->neighbor < 3 || p->neighbor > 7)) {
                // If even our latest reads are high, try the smallest
                // remaining charge the quiet word lets us target.
                int edge = (p->fallback + 4) / 3 * 3;
                if ((p->assist == UP_ADAPT || p->assist == UP_WORD) && p->setting.up < edge &&
                    q > 7 && p->neighbor > 7) {
                    p->setting.up = edge;
                    p->spread = false;
                    search_up(p, p->bank == WIDE_BANK ? 3 : 0);
                    return;
                }
                p->setting.up = 0;
                p->setting.extra = 0;
                p->setting.read = p->fallback;
                q = 5;
            }
            p->ready = q > 0 && q < 9;
            p->failed = !p->ready;
        } else
            ask(p);
    } else if (q < 5) {
        p->low = 35;
        p->high = p->setting.read;
        p->question = MOVE_READS;
        ask(p);
    } else
        center(p, q);
}
