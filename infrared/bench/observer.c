#include "session.h"
#include <assert.h>
#include <math.h>
#include <string.h>

// Match the stop and length of one whole train, once. The reader can
// consult neither ledger. Byte identity, ordering and timing are independent.
void audit_publication(Endpoint *e, Endpoint *other, double end) {
    Scope *p = e->scope;
    e->decoded += p->pending;
    // Audit only. Match the last stop, including queued cartridge writes.
    unsigned i = 0;
    while (i < other->written && fabs(other->ledger[i].end - end) > 25)
        i++;
    if (i == other->written || i + 1 < p->pending || !other->ledger[i].last ||
        other->ledger[i].offset + 1u != p->pending || other->ledger[i].matched)
        e->phantom += p->pending;
    else {
        other->ledger[i].matched = true;
        for (unsigned j = 0; j < p->pending; j++)
            e->wrong += other->ledger[i + 1 - p->pending + j].data != p->packet[j];
    }
}

void observe_bytes(Stream *s, const uint8_t *wire, unsigned n) {
    assert(n <= sizeof(s->data) - s->len && "Keep every wire byte in the observer");
    memcpy(s->data + s->len, wire, n);
    s->len += n;
}

// Recompute a checksum on wire bytes, independently of either game.
void reseal(uint8_t *wire, unsigned n) {
    unsigned sum = 2;
    for (unsigned i = 0; i < n; i++)
        if (i != 2 && i != 3)
            sum += (wire[i] ^ 0xaa) << (i % 2 ? 0 : 8);
    while (sum > 65535)
        sum = (sum >> 16) + (sum & 65535);
    wire[2] = sum ^ 0xaa;
    wire[3] = (sum >> 8) ^ 0xaa;
}

// In a first-attempt meeting, the earlier walker sends a probe into an empty
// room. The later one becomes initiator. The cartridge is already listening.
static bool delivered(const uint8_t *tx, unsigned sent, const uint8_t *rx, unsigned received,
                      bool first) {
    if (first && (!sent || tx[0] != 0x56))
        return false;
    return sent == received + first && received && !memcmp(tx + first, rx, received);
}

static bool terminal(const uint8_t *wire, uint32_t token, uint8_t cmd, uint8_t arg,
                     const uint8_t *identity) {
    uint8_t expected[8 + DEVICE_ID_BYTES] = {cmd, arg};
    unsigned n = identity ? sizeof(expected) : 8;
    for (unsigned i = 0; i < 4; ++i)
        expected[4 + i] = token >> (8 * i);
    if (identity)
        memcpy(expected + 8, identity, DEVICE_ID_BYTES);
    for (unsigned i = 0; i < n; ++i)
        expected[i] ^= 0xaa;
    reseal(expected, n);
    return !memcmp(wire, expected, n);
}

const char *transfer_error(const Hgss *ds, unsigned role, const Traffic *peer, const uint8_t *image,
                           const uint8_t *tx, unsigned sent, const uint8_t *rx, unsigned received) {
    const Stream *in = &peer->received, *out = &peer->sent;
    unsigned published = out->len;
    if (ds) {
        // HGSS ends every job with F4. A receiver can already have left
        // or can read F4 in the same burst as the terminal command.
        if (published < 8 || !terminal(out->data + published - 8, ds->token, 0xf4, 1, NULL))
            return "missing or incorrect F4 at cartridge exit";
        if (received == published - 8)
            published -= 8;
        // Reset, Return and Collect close their reader on the DS before
        // the final walker reply. Check that reply independently.
        DsMode mode = ds->job->mode;
        if (ds->state == COMPLETE &&
            (mode == DS_RESET || mode == DS_RETURN || mode == DS_COLLECT)) {
            unsigned n = mode == DS_RESET ? 48 : 8;
            unsigned cmd = mode == DS_RESET ? 0x2a : mode == DS_RETURN ? 0x50 : 0x68;
            const uint8_t *id = mode == DS_RESET ? image + EEPROM_ID_PRIMARY : NULL;
            if (sent != in->len + n || !terminal(tx + in->len, ds->token, cmd, 2, id))
                return "missing or incorrect walker reply after cartridge exit";
            sent -= n;
        }
    }
    if (!delivered(tx, sent, in->data, in->len, !ds && role == IR_PHASE_INITIATOR))
        return "peer consumed different bytes than the local game sent";
    if (!delivered(out->data, published, rx, received, !ds && role == IR_PHASE_RESPONDER))
        return "local game consumed different bytes than the peer sent";
    return NULL;
}
