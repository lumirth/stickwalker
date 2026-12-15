#include "hgss.h"
#include "play.h"
#include "draw.h"
#include "bytes.h"
#include "stroll.h"
#include "walker.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Poll on every watch-clock edge and every byte completion. Stop immediately
// on an unexpected turn, including a retry during a delayed transmission.
static void idle_before(Walker *w, u32 until) {
    assert(until >= w->now);
    for (u32 t = (w->now / COUNT + 1) * COUNT; t < until && !w->done; t += COUNT) {
        poll_walker(w, t, NO_BYTE);
        assert(!w->tx.size && "Overlapping turns require a collision model");
    }
}

void deliver(Walker *w, Burst b) {
    assert(b.size && b.start >= w->now);
    u32 at = b.start;
    for (unsigned i = 0; i < b.size; i++) {
        at += CHAR_TIME;
        idle_before(w, at);
        if (w->done)
            return;
        poll_walker(w, at, b.wire[i]);
        assert(!w->tx.size);
    }
    u32 close = (at / COUNT + 5) * COUNT;
    idle_before(w, close);
    assert(w->state.irReceivedBytes == b.size);
    poll_walker(w, close, NO_BYTE);
    assert(!w->state.irReceivedBytes);
}

void expire(Walker *w, unsigned elapsed) {
    // A bad checksum returns without resetting the reference at dispatch.
    assert((u16)(w->now / COUNT - w->state.irTimerReference) == elapsed);
    u32 deadline = (w->now / COUNT - elapsed + 3201) * COUNT;
    idle_before(w, deadline);
    assert(!w->done);
    poll_walker(w, deadline, NO_BYTE);
}

static u8 command(Burst b) {
    assert(b.size);
    return b.wire[0] ^ 0xaa;
}

static void check_discovery(void) {
    Walker a;
    provision(&a, 1, RAM_CONTROL);
    begin(&a, 65534 * COUNT + 103);
    for (unsigned i = 1; i <= 20; i++) {
        assert(!a.done && a.tx.size == 1 && a.tx.wire[0] == 0x56);
        u32 next = a.state.randomState * 1664525u + 1013904223u;
        u32 expected = (a.now / COUNT + 3201 + ((next >> 5) & 15) * 96) * COUNT;
        expire(&a, 0);
        assert(a.work.irc.work.timeoutRetryCount == i);
        if (i < 20)
            assert(a.tx.start == expected);
    }
    assert(a.done && !a.tx.size && a.state.irResult == IR_RESULT_NO_RESPONSE);

    // At 95 ms, a wrong single byte is still activity. The next probe
    // follows a whole quiet period measured from that byte, across wrap.
    provision(&a, 1, RAM_CONTROL);
    begin(&a, 65534 * COUNT + 103);
    Burst stray = {.start = a.now + 3100 * COUNT, .size = 1, .wire = {0x57}};
    deliver(&a, stray);
    assert(!a.tx.size && !a.work.irc.work.timeoutRetryCount);
    expire(&a, 5);
    assert(a.work.irc.work.timeoutRetryCount == 1 && a.tx.size == 1 &&
           a.tx.start >= stray.start + 3200 * COUNT &&
           "Count inactivity from the last byte, including unrelated singletons");
}

static void check_limits(void) {
    Walker w;
    provision(&w, 3, RAM_CONTROL);
    begin(&w, 0);
    // A full window is legal. The next byte without a gap ends reception.
    for (unsigned i = 1; i <= 137; i++) {
        u32 t = (10 + i) * CHAR_TIME;
        idle_before(&w, t);
        poll_walker(&w, t, 0xaa);
        assert(w.done == (i == 137));
    }
    assert(w.state.irResult == IR_RESULT_RECEIVE_OVERFLOW);

    begin(&w, w.now + 10 * COUNT);
    for (unsigned i = 1; i <= 20; i++) {
        // AA on the wire decodes to zero, including the checksum. Seed is 2.
        Burst bad = {.start = w.now + 10 * COUNT, .size = 8};
        memset(bad.wire, 0xaa, bad.size);
        deliver(&w, bad);
        assert(w.work.irc.work.checksumFailureCount == i && w.done == (i == 20));
    }
    assert(w.state.irResult == IR_RESULT_CONNECTION_ERROR && !w.work.irc.work.timeoutRetryCount);
}

void check_gift(const Walker *w, bool awarded) {
    WalkData walk;
    memcpy(&walk, w->image + EEPROM_WALK, sizeof(walk));
    u8 id = w->image[EEPROM_OWN_RECORDS + offsetof(PeerRecords, deviceId)];
    assert(walk.friendItems[0].idLe == (awarded ? 100 + id : 0));
    assert(walk.friendItems[1].idLe == 0);
    assert(walk.diary[0].action == (awarded ? 10 : 0));
    assert(walk.diary[1].action == 0);
    const u8 *history = w->image + EEPROM_PEER_RECORDS + sizeof(PeerRecords);
    PeerRecords empty = {0};
    assert(
        !memcmp(history, awarded ? w->image + EEPROM_PEER_RECORDS : (u8 *)&empty, sizeof(empty)));
    assert(!memcmp(history + sizeof(empty), &empty, sizeof(empty)));
}

enum Fault { NORMAL, UNDETECTED, DAMAGED_PAGE, BEFORE_COMMIT, LOST_ACK, RECONNECT };

static void trade(Walker *a, Walker *b, enum Fault fault, u32 start) {
    // A's initial probe precedes B's arrival. B probes and A answers.
    begin(a, start);
    begin(b, start + 10 * COUNT);
    Walker *from = b, *to = a;
    unsigned commits = 0, bytes = 0, bursts = 0;
    for (unsigned turn = 0; turn < 128; turn++) {
        Burst sent = from->tx;
        if (!sent.size)
            break;
        if (fault == DAMAGED_PAGE && command(sent) == 0x02) {
            sent.wire[12] ^= 1;
        }
        if (fault == UNDETECTED && command(sent) == 0x02 && sent.wire[1] == (0xdc ^ 0xaa)) {
            // First record page. Equal and opposite changes in the high
            // bytes of adjacent words leave the packet sum untouched.
            assert(sent.size == 136);
            sent.wire[8 + 48] ^= 1;
            sent.wire[8 + 50] ^= 1;
        }
        if (command(sent) == 0x16) {
            commits++;
            if ((fault == BEFORE_COMMIT && commits == 1) || (fault == LOST_ACK && commits == 2))
                break;
        }
        bytes += sent.size;
        bursts++;
        deliver(to, sent);
        from = to;
        to = from == a ? b : a;
    }
    if (fault == NORMAL) {
        assert(bursts == 53 && bytes == 3274);
        printf("RAM control, heard probe through completion: %u bursts, %u bytes, %.3f ms model "
               "time.\n",
               bursts, bytes, ((a->now > b->now ? a->now : b->now) - start - 10 * COUNT) / 7372.8);
    }
    if (!a->done)
        expire(a, 0);
    if (!b->done)
        expire(b, fault == DAMAGED_PAGE ? 5 : 0);
    assert(a->done && b->done);
    if (fault == RECONNECT) {
        assert(!commits && a->state.irResult == IR_RESULT_PEER_ALREADY_SEEN);
        assert(b->state.irResult == IR_RESULT_PEER_ALREADY_SEEN);
        return;
    }
    assert(a->work.irc.work.handshakePhase == IR_PHASE_RESPONDER);
    assert(b->work.irc.work.handshakePhase == IR_PHASE_INITIATOR);
    assert(a->work.irc.work.sessionToken ==
           __builtin_bswap32(a->state.randomState ^ b->state.randomState));
    assert(a->work.irc.work.sessionToken == b->work.irc.work.sessionToken);
    bool complete = fault == NORMAL || fault == UNDETECTED;
    assert(a->state.irResult == (complete ? IR_RESULT_NONE : IR_RESULT_CONNECTION_ERROR));
    assert(b->state.irResult ==
           (complete || fault == LOST_ACK ? IR_RESULT_NONE : IR_RESULT_CONNECTION_ERROR));
    assert(b->work.irc.work.checksumFailureCount == (fault == DAMAGED_PAGE));
    assert(commits == (fault == DAMAGED_PAGE ? 0 : fault == BEFORE_COMMIT ? 1 : 2));
    if (commits) {
        // Both slot-zero records already changed, even if neither side finishes.
        assert(!memcmp(a->image + EEPROM_PEER_RECORDS, b->image + EEPROM_OWN_RECORDS,
                       sizeof(PeerRecords)));
        const size_t icon = EEPROM_COURSE + offsetof(CourseResources, pokemonImage);
        const size_t size = sizeof(((CourseResources *)0)->pokemonImage);
        assert(!memcmp(a->image + EEPROM_PEER_IMAGE, b->image + icon, size));
        assert(!memcmp(b->image + EEPROM_PEER_IMAGE, a->image + icon, size));
        PeerRecords expected;
        memcpy(&expected, a->image + EEPROM_OWN_RECORDS, sizeof(expected));
        if (fault == UNDETECTED) {
            expected.trainerHouseData[0] ^= 1;
            expected.trainerHouseData[2] ^= 1;
            assert(memcmp(&expected, a->image + EEPROM_OWN_RECORDS, sizeof(expected)));
        }
        assert(!memcmp(b->image + EEPROM_PEER_RECORDS, &expected, sizeof(expected)));
    }
}

static void check_trade(enum Fault fault) {
    Walker a, b;
    provision(&a, 1, RAM_CONTROL);
    provision(&b, 2, RAM_CONTROL);
    trade(&a, &b, fault, 65000 * COUNT + 223);
    check_gift(&a, fault == NORMAL || fault == UNDETECTED);
    check_gift(&b, fault == NORMAL || fault == UNDETECTED || fault == LOST_ACK);
    if (fault == LOST_ACK) {
        trade(&a, &b, RECONNECT, (a.now > b.now ? a.now : b.now) + 100 * COUNT);
        check_gift(&a, false);
        check_gift(&b, true);
    }
}

// Assume a whole burst becomes a range at the first poll after its last
// character. Use a possible nominal poll interval, ignoring SPI costs.
static uint64_t os_ticks(u32 at) {
    return (uint64_t)at * 33514 * 1000 / (GRID_HZ * 64);
}

static Burst console_poll(Hgss *ds, Burst b, u32 period) {
    u32 end = b.start + b.size * CHAR_TIME;
    u32 at = ((end + period - 1) / period) * period;
    read_range(ds, os_ticks(at), b.size, b.wire);
    Burst out = {.start = at, .size = ds->writes ? ds->size[0] : 0};
    memcpy(out.wire, ds->wire[0], out.size);
    return out;
}

static Burst connect_console(Walker *w, Hgss *ds, u32 period) {
    provision(w, 3, RAM_CONTROL);
    begin(w, 0);
    Burst response = console_poll(ds, w->tx, period);
    assert(ds->state == PENDING && command(response) == 0xfa);
    deliver(w, response);
    assert(command(w->tx) == 0xf8);
    Burst status = console_poll(ds, w->tx, period);
    assert(ds->state == LINKED && command(status) == 0x20);
    assert(ds->token == w->work.irc.work.sessionToken);
    return status;
}

enum ConsoleCase { SEPARATE, JOINED, BAD_CHECKSUM };

static void check_console(enum ConsoleCase test, u32 period) {
    Walker w;
    Hgss ds = {.token = 0xabcdef01};
    Burst status = connect_console(&w, &ds, period);
    deliver(&w, status);
    assert(command(w.tx) == 0x22);
    // Status request alone writes both mirrors and walk watts, before
    // registration is even checked by the game.
    const u8 *save = w.image + EEPROM_SAVE_PRIMARY;
    assert(!memcmp(save, w.image + EEPROM_SAVE_BACKUP, sizeof(SaveData) + 1));
    assert(!memcmp(save, "\x00\x01\x23\x45", 4));
    assert(!memcmp(w.image + EEPROM_WALK + 10, "\x01\x23", 2));
    if (test == BAD_CHECKSUM)
        w.tx.wire[20] ^= 1;
    Burst reply = console_poll(&ds, w.tx, period);
    if (test == BAD_CHECKSUM) {
        assert(!ds.writes && ds.errors == 1 && !ds.steps);
        read_range(&ds, ds.last + 52365, 0, NULL);
        assert(ds.state == LINKED);
        read_range(&ds, ds.last + 52366, 0xba, NULL); // Over B9 reads as empty.
        assert(ds.state == TIMED_OUT && ds.result == 2 && !ds.writes);
        expire(&w, 0);
        assert(w.done && w.state.irResult == IR_RESULT_CONNECTION_ERROR);
    } else {
        assert(ds.state == REGISTERED && ds.steps == 0x012345 && ds.writes == 2);
        assert(command(reply) == 0x36 && ds.wire[1][0] == (0xf4 ^ 0xaa));
        if (test == JOINED) {
            // Hypothesis: consecutive SPI writes leave no UART gap at all.
            memcpy(reply.wire + 8, ds.wire[1], 8);
            reply.size = 16;
            deliver(&w, reply);
            assert(!w.done && w.work.irc.work.checksumFailureCount == 1);
            expire(&w, 5);
            assert(w.done && w.state.irResult == IR_RESULT_CONNECTION_ERROR);
        } else {
            // With enough separation the walker has finished before F4 arrives.
            deliver(&w, reply);
            assert(w.done && w.state.irResult == IR_RESULT_REJECTED);
        }
    }
}

static void check_deadline(int late) {
    Walker w;
    Hgss ds = {.token = 0xfedcba98};
    Burst status = connect_console(&w, &ds, 29492);
    // Delay the DS turn so its first byte is pending on the first expired
    // poll, or one simulation unit later.
    status.start = (w.now / COUNT + 3201) * COUNT - CHAR_TIME + late;
    deliver(&w, status);
    if (late) {
        assert(w.done && w.state.irResult == IR_RESULT_CONNECTION_ERROR);
        assert(w.image[EEPROM_WALK + 10] == 0);
    } else {
        assert(!w.done && command(w.tx) == 0x22);
        assert(w.image[EEPROM_WALK + 10] == 1);
    }
}

static void check_lost_response(u8 id, bool pending) {
    Walker w;
    provision(&w, id, RAM_CONTROL);
    begin(&w, 0);
    Hgss ds = {.token = 0x01234567};
    const u32 period = 29492;
    Burst lost = console_poll(&ds, w.tx, period);
    assert(command(lost) == 0xfa);
    u32 t = period * 2;
    for (unsigned expiry = 1; expiry <= 1u + pending; ++expiry) {
        expire(&w, 0);
        assert(command(w.tx) == 0xfc && w.work.irc.work.timeoutRetryCount == expiry);
        for (; t < w.tx.start + CHAR_TIME; t += period)
            read_range(&ds, os_ticks(t), 0, NULL);
        bool early = pending && expiry == 1;
        assert(ds.state == (early ? PENDING : LISTEN));
        Burst response = console_poll(&ds, w.tx, period);
        t += period;
        if (early) {
            assert(ds.state == PENDING && !ds.writes && ds.last == os_ticks(period * 25));
        } else {
            assert(command(response) == 0xfa && !memcmp(lost.wire, response.wire, 8) &&
                   "Rearm the passive worker after an unacknowledged response");
            deliver(&w, response);
        }
    }
    assert(command(w.tx) == 0xf8);
    Burst status = console_poll(&ds, w.tx, period);
    assert(command(status) == 0x20 && ds.state == LINKED &&
           ds.token == w.work.irc.work.sessionToken);
}

static void check_wrong_token(void) {
    Walker w;
    Hgss ds = {.token = 0x12345678};
    Burst status = connect_console(&w, &ds, 29492);
    // Swap entire words. A valid checksum alone cannot admit this request.
    for (int i = 4; i < 6; i++) {
        u8 tmp = status.wire[i];
        status.wire[i] = status.wire[i + 2];
        status.wire[i + 2] = tmp;
    }
    deliver(&w, status);
    assert(!w.tx.size && !w.work.irc.work.checksumFailureCount);
    assert(!w.image[EEPROM_WALK + 10]);
    expire(&w, 0);
    assert(w.done && w.state.irResult == IR_RESULT_CONNECTION_ERROR);
}

#include "receiver.h"
#include "visit.h"
#include "sight.h"
#include <stdlib.h>
void check_game(void);
void check_physical(void);
void turns(void);
void check_listener(void);
void check_twins(void);
void frontier(void);
void conversations(bool nonlinear);
void envelope(void);
void standard(bool expanded);

int main(int argc, char **argv) {
    static const char *const studies[] = {
        [FIELD] = "--field", [FRINGE] = "--fringe", [WEAK] = "--weak", [GLARE] = "--glare",
        [DISTANCE] = "--distance", [BEARING] = "--bearing",
        [DOME] = "--dome", [TILT] = "--tilt", [SHADE] = "--shade"};
    if (argc == 11 || argc == 12) {
        unsigned first = atoi(argv[2]), count = atoi(argv[3]);
        const char *name = argv[1], *price = argv[4];
        Conditions scene = {.noise_mv = atof(argv[5]), .lumped = atoi(argv[6]),
                            .edge_fc = atof(argv[7]), .step_mv = atof(argv[8]),
                            .scheduled = strcmp(argv[9], "draw") != 0,
                            .stagger_ms = atof(argv[9]),
                            .moving = strcmp(argv[10], "still") != 0,
                            .turn_ms = atof(argv[10]),
                            .tip_mm = argc == 12 ? atof(argv[11]) : 0};
        for (unsigned i = 0; i < sizeof(studies) / sizeof(*studies); ++i) {
            if (!strcmp(name, studies[i])) {
                field(first, count, price, scene, i);
                return 0;
            }
        }
        bool mounted = !strcmp(name, "--twins");
        if (mounted || !strcmp(name, "--visits"))
            visits(first, mounted ? MEETING_POINTS : count, price, scene, mounted);
        else if (!strcmp(name, "--cards"))
            cards(first, price, scene);
        else if (!strcmp(name, "--trips"))
            trips(first, count, price, scene);
        else
            return 2;
        return 0;
    }
    if (argc == 7 && !strcmp(argv[1], "--diversity")) {
        diversity(atoi(argv[2]),atoi(argv[3]),argv[4],atof(argv[5]),atoi(argv[6]));
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "--socket")) {
        sockets(atoi(argv[2]), atoi(argv[3]));
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "--sights")) {
        sights(atoi(argv[2]), atoi(argv[3]));
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--aiming")) {
        aiming();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--match")) {
        matches();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--route")) {
        route();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--stability")) {
        stability();
        return 0;
    }
    if (argc == 2 && (!strcmp(argv[1], "--radio") || !strcmp(argv[1], "--phase"))) {
        sensitivity(!strcmp(argv[1], "--phase"));
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--game")) {
        check_game();
        check_meetings();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--envelope")) {
        envelope();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--life")) {
        conversations(true);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--frontier")) {
        frontier();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--conversation")) {
        conversations(false);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--turns")) {
        turns();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--standard")) {
        standard(true);
        return 0;
    }
    assert(argc == 1);
    check_draws();
    check_radio();
    check_storage();
    check_strolls();
    standard(false);
    check_listener();
    check_twins();
    check_physical();
    check_lost_response(22, true); // First jitter draw is zero.
    check_lost_response(1, false); // Seven units of backoff.
    check_wrong_token();
    check_console(SEPARATE, 29492);
    check_console(JOINED, 29492);
    check_console(SEPARATE, 40000);
    check_console(BAD_CHECKSUM, 29492);
    check_deadline(0);
    check_deadline(1);
    puts("HGSS registration refusal, range filtering and timeout edges passed.");
    check_discovery();
    check_limits();
    check_trade(NORMAL);
    check_trade(UNDETECTED);
    puts("Observed incorrect acceptance: two cancelling bit errors persisted in peer history.");
    check_trade(DAMAGED_PAGE);
    check_trade(BEFORE_COMMIT);
    check_trade(LOST_ACK);
    puts("Walker discovery, trade, faults and retained history passed.");
}
