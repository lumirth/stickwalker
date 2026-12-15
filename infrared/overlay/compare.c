// Check the fast cartridge during an actual run of the native game.
// The ARM worker sees the same initial buffers and inbound SPI ranges.
// No outputs go back into either endpoint from this observer.
#include "../../tests/game.h"
#include "hgss.h"
#include "outcome.h"
#include "console_data.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef bool (*Verify)(unsigned event, uint64_t tick, const void *data, unsigned n);
enum { BEGIN, READ, WRITE, END };

static Verify verify;
static Hgss ds;
static Host host;
static HgssJob job;

static bool start(void *unused) {
    (void)unused;
    return verify(BEGIN, ds.token, &job, sizeof(job));
}

static void stop(void *unused) {
    (void)unused;
}

static bool send(void *unused, const uint8_t *p, unsigned n) {
    (void)unused;
    if (ds.state > LINKED)
        return true;
    host.now += (n * 10000000u + 115199) / 115200;
    uint64_t tick = host.now * 33514 / 64000;
    if (!verify(READ, tick, p, n))
        return false;
    read_range(&ds, tick, n, p);
    for (unsigned i = 0; i < ds.writes; i++)
        if (!verify(WRITE, tick, ds.wire[i], ds.size[i]))
            return false;
    return true;
}

static int receive(void *unused, uint8_t *p, unsigned wait) {
    (void)unused;
    if (!ds.writes) {
        host.now += wait;
        return 0;
    }
    unsigned n = ds.size[0];
    memcpy(p, ds.wire[0], n);
    host.now += 4000 + n * 10000000u / 115200 + 300;
    ds.writes = 0;
    return n;
}

static uint8_t before[65536], after[65536];

static bool run(const Game *g, DsMode mode, unsigned result) {
    ds = (Hgss){.job = &job, .token = 0x51da9001 + host.now};
    job.mode = mode;
    g->boot();
    g->copy(before);
    g->step(0);
    if (before[0xed + 91] & 1) {
        g->step(2);
        g->step(0);
    }
    g->step(2);
    if (!verify(END, ds.result, &job, sizeof(job)))
        return false;
    assert(ds.result == result);
    g->copy(after);
    if (result == 15)
        assert(!console_outcome(&job, before, after));
    else
        assert(!memcmp(before, after, sizeof(before)));
    return true;
}

bool compare(const Game *g, Verify callback, unsigned seed, bool compressed) {
    verify = callback;
    host = (Host){.start = start,
                  .stop = stop,
                  .send = send,
                  .receive = receive,
                  .program_us = 800,
                  .id = 56};
    g->init(&host, NULL);
    console_data(&job, seed, compressed);
    if (!run(g, DS_COLLECT, 5) || !run(g, DS_RETURN, 5) || !run(g, DS_UPDATE, 5) ||
        !run(g, DS_SEND, 15) || !run(g, DS_SEND, 4) || !run(g, DS_UPDATE, 7))
        return false;
    job.trainer[4] ^= 1;
    if (!run(g, DS_RETURN, 8))
        return false;
    job.trainer[4] ^= 1;
    job.trainer[10] ^= 4;
    if (!run(g, DS_RETURN, 9))
        return false;
    job.trainer[10] ^= 4;
    job.trainer[12] ^= 1;
    if (!run(g, DS_COLLECT, 15))
        return false;
    if (!run(g, DS_RETURN, 11))
        return false;
    job.trainer[12] ^= 1;
    job.course[0] = 133;
    if (!run(g, DS_RETURN, 15) || !run(g, DS_RETURN, 6) || !run(g, DS_UPDATE, 15))
        return false;
    for (unsigned k = 0; k < 40; ++k)
        job.trainer[16 + k] = seed + k;
    return run(g, DS_RESET, 15) && run(g, DS_SEND, 15);
}
