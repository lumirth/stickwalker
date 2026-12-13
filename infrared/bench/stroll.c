#include "stroll.h"
#include "session.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void exchange(Walker *w, HgssJob *job, DsMode mode, unsigned expect) {
    w->now = 0;
    w->storage = (Storage){.serial = true, .program = (u32)(5000 * GRID_PER_US)};
    job->mode = mode;
    Cartridge c = {.period = 4000,
                   .pause = 1000,
                   .spi_byte = 4,
                   .processing = 80,
                   .write_gap = 100,
                   .game = {.job = job, .token = 0x576ffed1}};
    Endpoint *left = station(koi6002ae, 0), *right = station(koi6713bt, 0);
    left->walker = w;
    right->cart = &c;
    right->next = c.period;
    left->part.recovery = right->part.recovery = 60;
    simulate(left, right, 15000000);
    Hgss *ds = &c.game;
    if (ds->result != expect || !w->done || ds->errors)
        fprintf(stderr, "mode %02x result %u state %u walker %u last %02x/%02x pages %u reads %u\n",
                mode, ds->result, ds->state, w->state.irResult, left->last_command,
                right->last_command, ds->pages, ds->reads);
    assert(w->done && ds->result == expect && !ds->errors && left->probes == 1);
    if (mode == DS_RESET) {
        assert(!ds->steps && w->action == IR_CMD_RESET_ALL && !ds->reads && !ds->pages);
        free(left);
        free(right);
        return;
    }
    assert(ds->steps == 0x12345 && "Receive lifetime steps in H8 order");
    if (expect == 15) {
        if (mode == DS_COLLECT) {
            assert(
                w->state.irResult == IR_RESULT_CONNECTION_ERROR &&
                w->action == IR_CMD_GIFT_COLLECTION_COMMIT &&
                "A 100 us close overlaps the acknowledgement. Run the queued collection on expiry");
        }
        unsigned pages = mode == DS_SEND ? 368 : mode == DS_UPDATE ? 87 : 0;
        unsigned reads = mode == DS_SEND ? 0 : mode == DS_UPDATE ? 41 : mode == DS_RETURN ? 85 : 70;
        assert(ds->reads == reads && ds->pages == pages);
        assert((pages && job->compressed) == !!ds->packed);
        printf("HGSS %02x %s  TX %u B, RX %u B, %u/%u packed, last wire %.3f s, game %.3f s\n",
               mode, job->compressed ? "LZ" : "plain", right->sent, left->sent, ds->packed, pages,
               fmax(left->tx_end, right->tx_end) / 1e6, w->now / (double)GRID_HZ);
    } else
        assert(w->state.irResult == IR_RESULT_REJECTED && !ds->pages && !ds->reads);
    free(left);
    free(right);
}

static void check_course(const Walker *w, const HgssJob *j) {
    const uint8_t *s = w->image + 0xed;
    assert(!memcmp(s, j->trainer, 16) && !memcmp(s + 72, j->trainer + 72, 18));
    assert((s[91] & 7) == 3 && !s[92] && w->state.rolloverHourBcd == 4);
    assert(w->state.save.rtcSeconds == 0x12345678);
    assert(!memcmp(s + 16, j->device + 16, 40) && !memcmp(s + 16, j->record + 8, 40));
    assert(!memcmp(j->record, w->image + 0xcc00, sizeof(j->record)));
    assert(!memcmp(j->course, w->image + 0x8f00, sizeof(j->course)));
    assert(w->image[0xce80 + 0x8c + 0x84] == 0x19 && "Write the walk-start diary entry");
}

void check_strolls(void) {
    for (unsigned packed = 0; packed <= 1; packed++) {
        HgssJob j;
        console_data(&j, 0xc041c1e + packed, packed);
        j.trainer[91] = 4 << 3; // Nonzero rollover exercises the packed status byte.
        Walker w;
        provision_new(&w, 13);
        exchange(&w, &j, DS_SEND, 15);
        check_course(&w, &j);
        assert(!memcmp(w.image + 0x280, j.resources, sizeof(j.resources)));
        exchange(&w, &j, DS_SEND, 4);
        exchange(&w, &j, DS_UPDATE, 7);
        j.trainer[12] ^= 1;
        exchange(&w, &j, DS_RETURN, 11);
        j.trainer[12] ^= 1;
        j.trainer[4] ^= 1;
        exchange(&w, &j, DS_RETURN, 8);
        j.trainer[4] ^= 1;
        w.state.save.watts = 0x1234;
        w.image[0xce80 + 60] = 93;
        w.image[0xce80 + 96] = 101;
        w.image[0xce80 + 0x70] = 37;
        w.image[0xde24 + 57] = 0xab;
        j.trainer[96] ^= 4; // A different console clock would jump by over two years.
        exchange(&w, &j, DS_COLLECT, 15);
        assert(w.state.save.rtcSeconds == 0x12345678 &&
               "Send a zero time on collection as in overlay 112 at 6BBC");
        j.trainer[96] ^= 4;
        assert(j.walk[10] == 0x12 && j.walk[11] == 0x34 && j.walk[60] == 93);
        assert(j.walk[96] == 101 && j.walk[0x70] == 37 && j.friends[57] == 0xab);
        assert(!w.image[0xce80 + 60] && !w.image[0xce80 + 96] && !w.state.save.watts);
        check_course(&w, &j);
        w.image[0xb800 + 82] = 0x91;
        w.image[0xce80 + 12] = 33;
        exchange(&w, &j, DS_RETURN, 15);
        assert(!memcmp(j.name, j.course, sizeof(j.name)) && j.walk[12] == 33);
        assert(j.events[82] == 0x91 && j.friends[57] == 0xab);
        assert((w.image[0xed + 91] & 3) == 1 && !w.image[0xce80 + 12] && !w.image[0xde24 + 57]);
        exchange(&w, &j, DS_RETURN, 6);
        j.course[0] = 135;
        j.trainer[4] ^= 55;
        j.trainer[8] ^= 2;
        exchange(&w, &j, DS_UPDATE, 15);
        check_course(&w, &j);
        w.image[0xb800 + 82] = 0x92;
        w.image[0xde24 + 57] = 0xad;
        exchange(&w, &j, DS_RESET, 15);
        assert(w.image[0xb800 + 82] == 0x92 && !w.image[0xde24 + 57]);
        assert(!w.state.save.totalSteps && !w.state.flags.bits.registered);
        assert(w.image[0xed + 16] == 13 && !w.image[0xed + 91]);
    }
}
