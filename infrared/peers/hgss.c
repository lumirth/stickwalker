// US HGSS overlay 112. See docs/protocol.md for the entry points.
// The cartridge supplies only byte ranges and OS time to this worker.
#include "hgss.h"
#include <assert.h>
#include <string.h>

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

static void send(Hgss *ds, uint8_t command, uint8_t arg, const uint8_t *data, unsigned n) {
    assert(ds->writes < 2 && n <= 128);
    ds->size[ds->writes] = 8 + n;
    uint8_t *b = ds->wire[ds->writes++];
    b[0] = command;
    b[1] = arg;
    b[2] = b[3] = 0;
    for (unsigned i = 0; i < 4; i++)
        b[4 + i] = ds->token >> (8 * i);
    if (n)
        memcpy(b + 8, data, n);
    uint16_t sum = checksum(b, 8 + n);
    b[2] = sum;
    b[3] = sum >> 8;
    for (unsigned i = 0; i < 8 + n; i++)
        b[i] ^= 0xaa;
}

static void request(Hgss *ds, uint8_t command, uint8_t response) {
    send(ds, command, 1, NULL, 0);
    ds->expected = response;
}

static void finish(Hgss *ds, unsigned result) {
    ds->result = result;
    ds->state = result == 15 ? COMPLETE : result == 4 ? REGISTERED : REFUSED;
    request(ds, 0xf4, 0);
}

static unsigned eligibility(const HgssJob *j, const uint8_t *device) {
    unsigned flags = device[0x5b];
    if (!j || j->mode == DS_SEND)
        return (flags & 1) ? 4 : 0;
    if (!(flags & 1))
        return 5;
    const uint8_t *t = j->trainer;
    if (j->mode != DS_COLLECT) {
        bool returning = j->mode == DS_RETURN;
        if (returning != !!(flags & 2))
            return returning ? 6 : 7;
        if (returning && memcmp(t + 12, device + 12, 4))
            return 11;
        if (memcmp(t + (returning ? 4 : 0), device + (returning ? 4 : 0), 4))
            return 8;
        unsigned v = returning ? 10 : 8;
        if (((t[v] ^ device[v]) & 0xfc) || t[v + 1] != device[v + 1])
            return 9;
        if (!returning && memcmp(t + 12, device + 12, 4))
            return 11;
    }
    return device[0x5d] > t[0x5d] ? 10 : 0;
}

// Nitro LZ10 grammar, greedy matches within a single EEPROM page. As in
// 5D8C, an incompressible page travels verbatim. NitroSDK's SearchLZ scans from
// the oldest byte and keeps the first occurrence of an equal-length match.
static unsigned pack(const uint8_t *src, uint8_t *out) {
    out[0] = 0x10;
    out[1] = 128;
    out[2] = out[3] = 0;
    unsigned n = 4, pos = 0;
    while (pos < 128) {
        unsigned flags = n++;
        out[flags] = 0;
        for (unsigned mask = 128; mask && pos < 128; mask >>= 1) {
            unsigned best = 0, back = 0;
            for (unsigned d = pos; d >= 2; d--) {
                unsigned k = 0;
                while (k < 18 && pos + k < 128 && src[pos + k - d] == src[pos + k])
                    k++;
                if (k > best) {
                    best = k;
                    back = d;
                }
            }
            if (best >= 3) {
                out[flags] |= mask;
                out[n++] = (best - 3) << 4;
                out[n++] = back - 1;
                pos += best;
            } else
                out[n++] = src[pos++];
            if (n >= 128)
                return 128;
        }
    }
    return n;
}

static void transfer(Hgss *ds) {
    unsigned n = ds->left < 128 ? ds->left : 128;
    ds->chunk = n;
    unsigned a = ds->address;
    if (ds->segment >= NAME) {
        ds->reads++;
        send(ds, 0x0c, 2, (uint8_t[]){a >> 8, a, n}, 3);
        ds->expected = 0x0e;
        return;
    }
    assert(!(a & 127));
    ds->pages++;
    if (ds->job->compressed && ds->segment != RECORD) {
        uint8_t encoded[130] = {0};
        if (n == 128) {
            unsigned length = pack(ds->cursor, encoded);
            if (length < 128) {
                ds->packed++;
                send(ds, a & 128, a >> 8, encoded, length);
            } else
                send(ds, (a & 128) | 2, a >> 8, ds->cursor, 128);
        } else {
            // 5D8C copies the short tail into a 128-byte slot. 5F84
            // transmits the entire slot but advances by the logical count.
            memcpy(encoded, ds->cursor, n);
            send(ds, (a & 128) | 2, a >> 8, encoded, 128);
        }
    } else
        send(ds, (a & 128) | 2, a >> 8, ds->cursor, n);
    ds->expected = 4;
}

static void segment(Hgss *ds, unsigned which) {
    HgssJob *j = ds->job;
    ds->segment = which;
#define RANGE(member, base)                                                                        \
    do {                                                                                           \
        ds->cursor = j->member;                                                                    \
        ds->left = sizeof(j->member);                                                              \
        ds->address = base;                                                                        \
    } while (0)
    switch (which) {
    case ASSETS:
        RANGE(resources, 0x0280);
        break;
    case COURSE:
        RANGE(course, 0xd700);
        break;
    case RECORD:
        memcpy(j->record + 8, j->device + 16, 40);
        RANGE(record, 0xd480);
        break;
    case NAME:
        RANGE(name, 0x8f00);
        break;
    case WALK:
        RANGE(walk, 0xce80);
        break;
    case EVENTS:
        RANGE(events, 0xb800);
        break;
    case FRIENDS:
        RANGE(friends, 0xde24);
        break;
    default:
        assert(0);
    }
#undef RANGE
    transfer(ds);
}

static void advance(Hgss *ds, const uint8_t *reply) {
    if (ds->segment >= NAME)
        memcpy(ds->cursor, reply, ds->chunk);
    ds->left -= ds->chunk;
    ds->address += ds->chunk;
    ds->cursor += ds->chunk;
    if (ds->left) {
        transfer(ds);
        return;
    }
    DsMode mode = ds->job->mode;
    switch (ds->segment) {
    case ASSETS:
        segment(ds, COURSE);
        return;
    case COURSE:
        segment(ds, RECORD);
        return;
    case RECORD:
        if (mode == DS_UPDATE) {
            segment(ds, WALK);
            return;
        }
        break;
    case NAME:
        segment(ds, WALK);
        return;
    case WALK:
        segment(ds, mode == DS_COLLECT ? FRIENDS : EVENTS);
        return;
    case EVENTS:
        if (mode == DS_RETURN) {
            segment(ds, FRIENDS);
            return;
        }
        break;
    case FRIENDS:
        break;
    }
    request(ds, 0x24, 0x26);
}

// Overlay 112, 6BBC. Collection never sets the walker's RTC. This
// includes a rejected request, which also carries the trainer record.
static void trainer(Hgss *ds, uint8_t command) {
    uint8_t data[sizeof(ds->job->trainer)];
    memcpy(data, ds->job->trainer, sizeof(data));
    if (ds->job->mode == DS_COLLECT)
        memset(data + 96, 0, 4);
    send(ds, command, 1, data, sizeof(data));
}

static void dispatch(Hgss *ds, unsigned command, const uint8_t *data) {
    HgssJob *j = ds->job;
    switch (command) {
    case 0x22: {
        for (unsigned i = 0; i < 4; i++)
            ds->steps = ds->steps << 8 | data[0x64 + i];
        if (j)
            memcpy(j->device, data, sizeof(j->device));
        unsigned reason = eligibility(j, data);
        if (reason) {
            if (j && j->mode == DS_COLLECT)
                trainer(ds, 0x64);
            else
                request(ds, (j ? j->mode : DS_SEND) + 4, 0);
            finish(ds, reason);
        } else if (j) {
            trainer(ds, j->mode);
            ds->expected = j->mode + 2;
        }
        break;
    }
    case 0x34:
        segment(ds, ASSETS);
        break;
    case 0x42:
        segment(ds, NAME);
        break;
    case 0x54:
        segment(ds, COURSE);
        break;
    case 0x62:
        segment(ds, WALK);
        break;
    case 4:
    case 0x0e:
        advance(ds, data);
        break;
    case 0x26:
        switch (j->mode) {
        case DS_RESET:
            assert(0 && "Reset closes directly after the handshake");
            break;
        case DS_SEND:
            request(ds, 0x38, 0x38);
            break;
        case DS_UPDATE:
            request(ds, 0x5a, 0x5a);
            break;
        case DS_RETURN:
            request(ds, 0x4e, 0);
            finish(ds, 15);
            break;
        case DS_COLLECT:
            request(ds, 0x66, 0);
            finish(ds, 15);
            break;
        }
        break;
    case 0x38:
    case 0x5a:
        finish(ds, 15);
        break;
    }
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
            request(ds, 0xfa, 0xf8);
        }
        return;
    }
    if (count < 4) {
        if (ds->state != LISTEN && (tick - ds->last) * 64 / 0x82ea >= 100) {
            // 5AD0 closes this handshake. Until F8, 76A8 still reports
            // search and the same worker can answer another FC.
            if (ds->state == PENDING) {
                ds->state = LISTEN;
                ds->expected = 0;
            } else {
                ds->state = TIMED_OUT;
                ds->result = 2;
            }
        }
        return;
    }
    uint16_t received = b[2] | b[3] << 8;
    b[2] = b[3] = 0;
    if (checksum(b, count) != received || count < 8) {
        if (ds->state == LINKED)
            ds->errors++;
        return;
    }
    ds->last = tick;
    uint32_t token = 0;
    for (unsigned i = 0; i < 4; i++)
        token |= (uint32_t)b[4 + i] << (8 * i);
    if (b[0] == 0xf8 && ds->state == PENDING && (b[1] == 1 || b[1] == 2)) {
        ds->token ^= token;
        ds->state = LINKED;
        if (ds->job && ds->job->mode == DS_RESET) {
            // 7484(1), 6B88. Supply the owner's RTC offset and 32 bytes of
            // OS entropy. No status read, and no wait for the walker's ID.
            send(ds, DS_RESET, 1, ds->job->trainer + 16, 40);
            finish(ds, 15);
        } else {
            request(ds, 0x20, 0x22);
        }
    } else if (ds->state == LINKED && token == ds->token && !ds->errors) {
        unsigned n = b[0] == 0x22 ? 104 : b[0] == 0x0e ? ds->chunk : 0;
        if (b[0] == ds->expected && count == 8 + n)
            dispatch(ds, b[0], b + 8);
        else
            ds->errors++;
    }
}
