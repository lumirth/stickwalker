#include "report.h"
#include <string.h>

// Little-endian SWIR v1. The first 32 bytes appear in STATUS. The export
// concatenates the header, optional socket reading, calibration, turns
// and one receive window. USB pages can start inside any of these.
enum {
    EXTERNAL = 1,
    SAVED = 2,
    CAL_LIMIT = 4,
    TURN_LIMIT = 8,
    CHECK_PARTNER = 16,
    TRACKING = 32,
    SOCKET = 64,
    TX = 1,
    RX,
    IDLE,
    INVALID,
    TX_FAILED,
};

typedef struct {
    uint8_t start, middle, finish, stride;
    uint16_t before, during, after;
} Gate;

typedef struct {
    Gate gate;
    uint16_t words[IR_CAL];
} Query;

typedef struct {
    Gate gate;
    uint16_t period;
    uint8_t quiet, spread;
} Setting;

typedef struct {
    char magic[4];
    uint8_t version, flags, result, fault;
    uint64_t start;
    uint32_t size, elapsed;
    uint16_t tx, rx, idle, invalid;
    uint16_t queries, mv;
    uint32_t heap, stack, bytes;
    Setting initial, last;
    uint16_t listen, after;
    uint32_t first, end;
} Header;

typedef struct {
    uint32_t at, duration;
    uint8_t kind, count;
    uint16_t pulses_or_period;
} Turn;

_Static_assert(sizeof(Header) == 88 && offsetof(Header, queries) == 32 && sizeof(Turn) == 12 &&
                   sizeof(Query) == 30,
               "Keep SWIR in sync with sw-host");

static Header h = {.magic = "SWIR", .version = 1};
static Query calibration[192];
static uint64_t observed;
static DiodeReading live;
static struct {
    DiodeReading reading;
    uint16_t age_ms;
} socket_info;
_Static_assert(sizeof(socket_info) == 16, "Keep the socket fields in sync with sw-host");
// 368 full page turns with headings take 63,296 bytes. The rest holds
// discovery, status, ping and confirmation even for an uncompressed stroll.
static uint8_t turns[65536];
// While still in discovery, turn records occupy only a few hundred
// bytes. Lend the far end to a failed reply until something new arrives.
enum { RESERVE = sizeof(turns) - IR_RING * sizeof(uint16_t) };
static const uint8_t *samples;

static unsigned ring_bytes(void) {
    return sizeof(uint16_t) * (h.end < IR_RING ? h.end : IR_RING);
}

static bool parked(void) {
    return samples == turns + RESERVE;
}

void ir_report_keep_burst(void) {
    // A probe starts its next listen immediately after transmission.
    // Save before that send, or just before a consecutive receive. Never
    // put the ring copy on the path between a request and its reply.
    if (h.listen != h.tx + h.rx + h.idle + h.invalid ||
        h.first >= h.end || parked() || h.bytes > RESERVE)
        return;
    memcpy(turns + RESERVE, samples, ring_bytes());
    samples = turns + RESERVE;
}

void ir_report_diode(uint64_t now, DiodeReading reading) {
    observed = now;
    live = reading;
}

void ir_report_begin(uint64_t now, unsigned mv, bool external) {
    h = (Header){.magic = "SWIR", .version = 1, .start = now, .mv = mv,
                 .flags = TRACKING | (external ? EXTERNAL : 0)};
    // Freeze the last inspection before the attempt. Removing or reseating
    // the diode on a result screen must never change the exported report.
    if (live.state && now - observed < 1000000) {
        socket_info.reading = live;
        socket_info.age_ms = (now - observed) / 1000;
        h.flags |= SOCKET;
    }
    samples = NULL;
}

static unsigned socket_bytes(void) {
    return h.flags & SOCKET ? sizeof(socket_info) : 0;
}

void ir_report_fault(IrFault fault) {
    if (!h.fault)
        h.fault = fault;
}

static Gate describe(Exposure g) {
    return (Gate){g.start, g.middle, g.finish, g.stride, g.before, g.during, g.after};
}

void ir_report_probe(Exposure gate, const uint16_t words[IR_CAL]) {
    if (h.queries >= sizeof(calibration) / sizeof(*calibration)) {
        h.flags |= CAL_LIMIT;
        return;
    }
    Query *q = calibration + h.queries++;
    q->gate = describe(gate);
    memcpy(q->words, words, sizeof(q->words));
}

static Setting setting(const Receiver *r) {
    return (Setting){describe(r->gate), r->period, r->quiet, r->spread};
}

void ir_report_aim(const Receiver *rx) {
    h.initial = setting(rx);
}

static void append(uint64_t start, uint64_t stop, const uint8_t *wire, unsigned n, unsigned kind,
                   unsigned detail, uint8_t a, uint8_t b) {
    if (h.flags & TURN_LIMIT)
        return;
    unsigned limit = parked() ? RESERVE : sizeof(turns);
    if (n > PW_IR_CAPACITY || h.bytes + sizeof(Turn) + 2 + n > limit) {
        h.flags |= TURN_LIMIT;
        return;
    }
    Turn t = {start - h.start, stop - start, kind, n, detail};
    memcpy(turns + h.bytes, &t, sizeof(t));
    h.bytes += sizeof(t);
    turns[h.bytes++] = a;
    turns[h.bytes++] = b;
    if (n)
        memcpy(turns + h.bytes, wire, n);
    h.bytes += n;
}

void ir_report_send(uint64_t start, uint64_t stop, const uint8_t *wire, unsigned count,
                    unsigned pulses, IrFault fault, IrCheck check) {
    ir_report_fault(fault);
    h.tx++;
    append(start, stop, wire, count, fault ? TX_FAILED : TX, pulses, check.low | (check.high << 4),
           check.action);
}

void ir_report_listen(uint64_t start, uint64_t stop, const uint8_t *wire, int count,
                      const Receiver *rx, unsigned after, unsigned first, unsigned end,
                      const uint16_t ring[IR_RING]) {
    unsigned kind = count > 0 ? RX : count == 0 ? IDLE : INVALID;
    h.rx += kind == RX;
    h.idle += kind == IDLE;
    h.invalid += kind == INVALID;
    if (kind != IDLE)
        samples = NULL;
    // Five bits for the three pulls in base three, two for stride
    // (zero means five), one for a landing at either end of travel.
    _Static_assert(IR_ADVANCE <= 128 && IR_RETARD <= 127,
                   "Update SWIR and sw-host when extending the tracking range");
    Exposure e = rx->gate;
    unsigned pulls = e.start + 3 * e.middle + 9 * e.finish;
    unsigned stride = e.stride == 5 ? 0 : e.stride;
    bool limit = (int)after == rx->min_after || (int)after == rx->max_after;
    append(start, stop, wire, count > 0 ? count : 0, kind, rx->period,
           pulls | (stride << 5) | (limit << 7), after - e.after);
    if (parked())
        return;
    h.listen = h.tx + h.rx + h.idle + h.invalid;
    h.last = setting(rx);
    h.after = after;
    h.first = first;
    h.end = end;
    samples = (const uint8_t *)ring;
}

void ir_report_end(uint64_t now, uint8_t result, PwIrOutcome outcome, unsigned heap, unsigned stack) {
    if (outcome == PW_IR_SAVED || outcome == PW_IR_REPLY_FAILED)
        h.flags |= SAVED;
    if (outcome == PW_IR_CHECK_PARTNER)
        h.flags |= CHECK_PARTNER;
    h.result = result;
    h.elapsed = now - h.start;
    h.heap = heap;
    h.stack = stack;
    h.size = sizeof(h) + socket_bytes() + h.queries * sizeof(Query) + h.bytes + ring_bytes();
}

unsigned ir_report_status(uint8_t *out) {
    memcpy(out, &h, offsetof(Header, queries));
    return offsetof(Header, queries);
}

unsigned ir_report_read(uint64_t start, uint32_t offset, uint8_t *out, unsigned limit) {
    if (start != h.start || offset >= h.size)
        return 0;
    const struct {
        const void *data;
        unsigned n;
    } parts[] = {
        {&h, sizeof(h)},
        {&socket_info, socket_bytes()},
        {calibration, h.queries * sizeof(Query)},
        {turns, h.bytes},
        {samples, ring_bytes()},
    };
    unsigned used = 0;
    for (unsigned i = 0; i < sizeof(parts) / sizeof(*parts) && used < limit; i++) {
        if (offset >= parts[i].n) {
            offset -= parts[i].n;
            continue;
        }
        unsigned n = parts[i].n - offset;
        if (n > limit - used)
            n = limit - used;
        memcpy(out + used, (const uint8_t *)parts[i].data + offset, n);
        used += n;
        offset = 0;
    }
    return used;
}
