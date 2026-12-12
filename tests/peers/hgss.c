// Independent translation of the documented subset in docs/protocol.md.
// No pw headers, packet builder, clock, EEPROM or knowledge of the sender.
#include "hgss.h"
#include <assert.h>
#include <stdlib.h>

static uint16_t checksum(const uint8_t *bytes, unsigned n) {
    uint32_t sum = 2;
    for (unsigned i = 0; i < n; i += 2) {
        sum += bytes[i] << 8;
        if (i + 1 < n)
            sum += bytes[i + 1];
    }
    while (sum > 0xffff)
        sum = (sum & 0xffff) + (sum >> 16);
    return sum;
}

static void send(Hgss *ds, uint8_t command) {
    assert(ds->writes < 2);
    uint8_t *b = ds->wire[ds->writes++];
    b[0] = command;
    b[1] = 1;
    b[2] = b[3] = 0;
    for (unsigned i = 0; i < 4; i++)
        b[4 + i] = ds->token >> (8 * i);
    uint16_t sum = checksum(b, 8);
    b[2] = sum;
    b[3] = sum >> 8;
    for (unsigned i = 0; i < 8; i++)
        b[i] ^= 0xaa;
}

void read_range(Hgss *ds, uint64_t tick, unsigned count, const uint8_t *wire) {
    assert(tick >= ds->last && ds->state <= LINKED);
    ds->writes = 0;
    uint8_t b[0xb9];
    if (count > sizeof(b))
        count = 0;
    for (unsigned i = 0; i < count; i++)
        b[i] = wire[i] ^ 0xaa;
    if (count == 1 && ds->state != LINKED && b[0] == 0xfc) {
        ds->last = tick;
        if (ds->state == LISTEN) {
            ds->state = PENDING;
            send(ds, 0xfa);
        }
        return;
    }
    if (count < 4) {
        if (ds->state != LISTEN && (tick - ds->last) * 64 / 0x82ea >= 100)
            ds->state = TIMED_OUT;
        return;
    }
    uint16_t received = b[2] | b[3] << 8;
    b[2] = b[3] = 0;
    if (checksum(b, count) != received) {
        if (ds->state == LINKED)
            ds->errors++;
        return;
    }
    // Short checksummed ranges could borrow old buffer contents. Outside scope.
    assert(count >= 8);
    ds->last = tick;
    uint32_t token = 0;
    for (unsigned i = 0; i < 4; i++)
        token |= (uint32_t)b[4 + i] << (8 * i);
    if (b[0] < 0xf0 && (ds->state != LINKED || token != ds->token))
        return;
    if (b[0] == 0xf8 && ds->state == PENDING) {
        ds->token ^= token;
        ds->state = LINKED;
        assert(b[1] == 1 || b[1] == 2); // Only supported callback arguments.
        send(ds, 0x20);
    } else if (b[0] == 0x22 && !ds->errors) {
        assert(count == 8 + 0x68);
        for (unsigned i = 0; i < 4; i++)
            ds->steps = ds->steps << 8 | b[8 + 0x64 + i];
        // Mode 32 with the first-registration gate enabled (6C52).
        if (!(b[8 + 0x5b] & 1))
            abort(); // A new pairing would require the rest of the game.
        send(ds, 0x36);
        send(ds, 0xf4);
        ds->state = REGISTERED;
    }
}
