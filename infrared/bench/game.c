// The actual Connect foreground speaks through the same host ABI on the
// desktop and on the board. Only this side of the ABI can see both images.
#include "../../tests/game.h"
#include "bytes.h"
#include "hgss.h"
#include "outcome.h"
#include "pokewalker_host.h"
#include "session.h"
#include "stroll.h"
#include <assert.h>
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    CLEAN,
    BAD_SUM,
    STALE_TOKEN,
    WRONG_PAGE,
    MALFORMED_LZ,
    EARLY_COMMIT,
    OTHER_RECORD,
    NO_COMMIT,
    CANCEL_PREPARED,
    RESET_SHORT,
    RESET_FOREIGN,
    RESET_BROKEN,
    RESET_CLOSE,
    RESET_KIND,
    RESET_LATE,
    NO_CLOSE,
    FAIL_RECEIPT,
} Fault;
typedef struct {
    Host host;
    const Game *game;
    Hgss ds;
    Walker *other;
    bool lead, drop_finish;
    uint64_t epoch;
    uint64_t since;
    unsigned attempts, max_turn, erases, sent, heard;
    bool joined, quiet;
    int cancel_at;
    Fault fault;
    bool injected;
} TrialGame;

static const RuntimeState *state(const TrialGame *t) {
    return t->game->state;
}

static bool start(void *arg) {
    TrialGame *t = arg;
    t->since = t->host.now;
    t->erases = t->host.erases;
    t->epoch = t->since - 2000;
    if (t->other && !t->lead)
        begin(t->other, 0);
    t->attempts = t->max_turn = t->sent = t->heard = 0;
    return true;
}

static void stop(void *arg) {
    TrialGame *t = arg;
    assert(t->host.erases == t->erases && "Reserve flash before discovery");
}

static bool send(void *arg, const uint8_t *b, unsigned count) {
    TrialGame *t = arg;
    t->attempts += count == 1;
    unsigned delay = t->host.now - t->since;
    if (delay > t->max_turn)
        t->max_turn = delay;
    uint64_t at = t->host.now;
    t->host.now += (count * 10000000u + 115199) / 115200;
    t->sent += count;
    Hgss *ds = &t->ds;
    if (t->other) {
        if (delay > 90000)
            fprintf(stderr, "slow peer turn %02x %u us\n", b[0] ^ 0xaa, delay);
        assert(delay <= 90000 && "Budget peer history and final publication");
        if (t->lead && count == 1) {
            begin(t->other, 4000 * GRID_PER_US);
            return true;
        }
        Burst burst = {.start = ceil((at - t->epoch) * GRID_PER_US), .size = count};
        memcpy(burst.wire, b, count);
        deliver(t->other, burst);
        return true;
    }
    if (t->fault == FAIL_RECEIPT && count >= 8 &&
        ((b[0] ^ 0xaa) == 0x38 || (b[0] ^ 0xaa) == 0x5a || (b[0] ^ 0xaa) == 0x50 ||
         (b[0] ^ 0xaa) == 0x68)) {
        t->injected = true;
        return false;
    }
    if (ds->state > LINKED) {
        if (ds->job->mode == DS_RESET) {
            assert(count == 48 && (b[0] ^ 0xaa) == 0x2a && (b[1] ^ 0xaa) == 2);
            for (unsigned k = 8; k < count; ++k)
                assert((b[k] ^ 0xaa) == t->host.id);
        } else {
            assert(count == 8 && ((b[0] ^ 0xaa) == 0x68 || (b[0] ^ 0xaa) == 0x50));
        }
        return true;
    }
    if (delay > 90000)
        fprintf(stderr, "slow turn %02x %u us at page %u\n", b[0] ^ 0xaa, delay, ds->pages);
    assert(delay <= 90000 && "Keep the full turn inside the earlier peer deadline");
    read_range(ds, t->host.now * 33514 / 64000, count, b);
    return true;
}

// Except BAD_SUM, each change crosses the frame check.
static int inject(TrialGame *t, uint8_t *out, unsigned n) {
    unsigned cmd = out[0] ^ 0xaa;
    if (t->injected || n < 8)
        return n;
    switch (t->fault) {
    case CLEAN:
    case FAIL_RECEIPT:
        return n;
    case NO_CLOSE:
        if (cmd != 0x66 && cmd != 0x4e && cmd != 0x38 && cmd != 0x5a)
            return n;
        t->injected = true;
        return 0;
    case RESET_LATE:
        if (cmd != 0x32)
            return n;
        out[0] = DS_RESET ^ 0xaa;
        n = 48;
        break;
    case RESET_SHORT:
    case RESET_FOREIGN:
    case RESET_BROKEN:
    case RESET_CLOSE:
    case RESET_KIND:
        if (cmd != DS_RESET)
            return n;
        t->injected = true;
        assert(n == 56);
        if (t->fault == RESET_BROKEN || t->fault == RESET_CLOSE) {
            out[t->fault == RESET_BROKEN ? 3 : 50] ^= 1;
            return n;
        }
        if (t->fault == RESET_FOREIGN)
            out[4] ^= 1;
        if (t->fault == RESET_KIND)
            out[1] = 2 ^ 0xaa;
        n = t->fault == RESET_SHORT ? 47 : 48;
        break;
    case NO_COMMIT:
    case CANCEL_PREPARED:
        if (cmd != 0x38)
            return n;
        t->injected = true;
        return t->fault == NO_COMMIT ? 0 : PW_IR_CANCELLED;
    case MALFORMED_LZ:
        if ((cmd & 0x7f) || n < 15 || n == 136)
            return n;
        out[12] = 0x80 ^ 0xaa; // Match with no previous bytes
        break;
    case OTHER_RECORD:
        if (t->ds.segment != RECORD || t->ds.address != 0xd480)
            return n;
        out[8 + 8] ^= 4;
        break;
    default:
        if (t->ds.pages != 295)
            return n;
        if (t->fault == BAD_SUM)
            out[2] ^= 4;
        if (t->fault == STALE_TOKEN)
            out[5] ^= 4;
        if (t->fault == WRONG_PAGE)
            out[0] ^= 128;
        if (t->fault == EARLY_COMMIT) {
            out[0] = 0x38 ^ 0xaa;
            out[1] = 1 ^ 0xaa;
            n = 8;
        }
        break;
    }
    t->injected = true;
    if (t->fault != BAD_SUM)
        reseal(out, n);
    return n;
}

static int receive(void *arg, uint8_t *out, unsigned timeout) {
    TrialGame *t = arg;
    Hgss *ds = &t->ds;
    t->heard++;
    if (t->heard == t->cancel_at)
        return PW_IR_CANCELLED;
    if (t->other) {
        Burst b = t->other->tx;
        if (!b.size || (t->drop_finish && (b.wire[0] ^ 0xaa) == 0x16)) {
            t->host.now += timeout;
            return 0;
        }
        uint64_t at = t->epoch + ceil(b.start / GRID_PER_US);
        assert(at >= t->host.now && at - t->host.now < timeout);
        t->host.now = at + ceil(b.size * CHAR_TIME / GRID_PER_US) + 300;
        t->since = t->host.now;
        memcpy(out, b.wire, b.size);
        return b.size;
    }
    if (!ds->writes) {
        t->host.now += timeout;
        return 0;
    }
    unsigned n = ds->size[0];
    memcpy(out, ds->wire[0], n);
    if (ds->writes == 2 && t->joined) {
        memcpy(out + n, ds->wire[1], ds->size[1]);
        n += ds->size[1];
    }
    t->host.now += 4000 + n * 10000000u / 115200 + 300;
    t->since = t->host.now;
    ds->writes = 0;
    return inject(t, out, n);
}

const Game *game_instance(unsigned index) {
    static const Game *instance[2];
    assert(index < 2);
    if (instance[index])
        return instance[index];
    void *lib = dlopen(index ? "./other.so" : "./game.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        fprintf(stderr, "%s\n", dlerror());
    assert(lib);
    instance[index] = dlsym(lib, "game");
    assert(instance[index] && instance[0] != instance[1] &&
           "Load a distinct library for each Stick so they own different saves and clocks");
    return instance[index];
}

static void init(TrialGame *t, unsigned id, unsigned program_us) {
    *t = (TrialGame){.game = game_instance(0)};
    t->host = (Host){.context = t,
                     .id = id,
                     .program_us = program_us,
                     .start = start,
                     .stop = stop,
                     .send = send,
                     .receive = receive};
    t->game->init(&t->host, NULL);
}

static void enter(TrialGame *t) {
    const Game *g = t->game;
    unsigned begins = t->host.starts;
    g->step(0);
    assert(state(t)->view == VIEW_HOME);
    if (state(t)->flags.bits.registered) {
        g->step(CENTER);
        assert(state(t)->view == VIEW_MAIN_MENU);
        g->step(0);
    }
    unsigned before = t->host.frames;
    g->step(CENTER);
    assert(t->host.starts == begins + 1 && t->host.stops == t->host.starts);
    assert(t->host.frames >= before + 2 && "Present both connection frames");
}

static void verify_result(const char *mismatch) {
    if (mismatch) {
        fprintf(stderr, "Wrong retained data: %s\n", mismatch);
        abort();
    }
}

static void operate(TrialGame *t, HgssJob *j, DsMode mode, unsigned result, unsigned view) {
    uint8_t before[65536], after[65536];
    t->game->copy(before);
    j->mode = mode;
    t->ds = (Hgss){.job = j, .token = 0x1f85d602 ^ (uint32_t)t->host.now};
    enter(t);
    if (t->ds.result != result || state(t)->view != view || t->attempts != 1) {
        fprintf(
            stderr,
            "mode %02x result %u errors %u view %u ir %u attempts %u cmd %02x pages %u reads %u\n",
            mode, t->ds.result, t->ds.errors, state(t)->view, state(t)->irResult, t->attempts,
            t->ds.wire[0][0] ^ 0xaa, t->ds.pages, t->ds.reads);
        abort();
    }
    assert(!t->ds.errors);
    t->game->copy(after);
    if (result == 15)
        verify_result(console_outcome(j, before, after));
    else
        assert(!memcmp(before, after, sizeof(before)) && "Keep the original save on refusal");
    if (result == 15 && !t->quiet)
        printf("Game %02x %s %u us flash, longest reply %u us, %u TX bytes\n", mode,
               j->compressed ? "LZ" : "plain", t->host.program_us, t->max_turn, t->sent);
}

void start_walk(uint8_t *image, uint32_t seed, uint8_t id) {
    TrialGame t;
    HgssJob j;
    init(&t, id, 800);
    t.quiet = true;
    console_data(&j, seed, true);
    operate(&t, &j, DS_SEND, 15, VIEW_WALK_START);
    t.game->boot();
    t.game->copy(image);
}

// After returning from a walk, one player needs a companion. The other
// sees the ordinary refusal. Incompatibility takes priority on both ends.
static void check_without_companion(TrialGame *t) {
    uint8_t before[65536], after[65536], partner[65536];
    t->game->copy(before);
    for (int lead = 0; lead < 2; lead++) {
        for (int incompatible = 0; incompatible < 2; incompatible++) {
            Walker w;
            DeviceStatus friend = {.registered = 1, .hasPokemon = 1,
                                   .firmwareCompatibility = incompatible};
            provision_as(&w, 44, RAM_CONTROL, friend);
            memcpy(partner, w.image, sizeof(partner));
            t->other = &w;
            t->lead = lead;
            enter(t);
            assert(w.done && w.state.irResult == IR_RESULT_REJECTED);
            unsigned expected = incompatible ? IR_RESULT_REJECTED : IR_RESULT_NO_POKEMON;
            assert(state(t)->view == VIEW_IR_RESULT && state(t)->irResult == expected &&
                   "Check the partner's eligibility before reporting a missing companion");
            t->other = NULL;
            t->game->boot();
            t->game->copy(after);
            assert(!memcmp(before, after, sizeof(before)) &&
                   !memcmp(partner, w.image, sizeof(partner)) &&
                   "Decline the visit before either walker changes history or awards a gift");
        }
    }
}

static void check_console(bool packed, unsigned program_us) {
    TrialGame t;
    init(&t, 0x6b, program_us);
    HgssJob j;
    console_data(&j, 0x5317eac3, packed);
    t.joined = packed;
    uint8_t image[65536], before[65536];
    t.game->copy(before);
    t.cancel_at = 310;
    operate(&t, &j, DS_SEND, 0, VIEW_HOME);
    assert(t.ds.pages > 281);
    t.game->copy(image);
    assert(!memcmp(before, image, sizeof(image)) && "Cancel restores even overlapped pages");
    t.game->boot();
    t.cancel_at = 0;
    if (packed) {
        for (Fault f = BAD_SUM; f <= CANCEL_PREPARED; f++) {
            t.fault = f;
            t.injected = false;
            operate(&t, &j, DS_SEND, 0, f == CANCEL_PREPARED ? VIEW_HOME : VIEW_IR_RESULT);
            assert(t.injected && !state(&t)->flags.bits.registered);
            t.game->boot();
            t.game->copy(image);
            assert(!memcmp(before, image, sizeof(image)) && "Rollback must survive reboot");
        }
        t.fault = CLEAN;
    }
    operate(&t, &j, DS_SEND, 15, VIEW_WALK_START);
    assert(state(&t)->flags.bits.registered && state(&t)->flags.bits.hasPokemon);
    t.game->boot();
    t.game->copy(image);
    assert(!memcmp(image + 0x280, j.resources, sizeof(j.resources)));
    assert(!memcmp(image + 0x8f00, j.course, sizeof(j.course)));
    assert(!memcmp(image + 0xcc00, j.record, sizeof(j.record)));
    assert(image[0xed + 16] == 0x6b && !memcmp(image + 0xed + 16, j.record + 8, 40));
    assert(!memcmp(image + 0xed, j.trainer, 16));
    assert(state(&t)->flags.bits.registered && state(&t)->flags.bits.hasPokemon);
    operate(&t, &j, DS_SEND, 4, VIEW_IR_RESULT);
    assert(state(&t)->irResult == IR_RESULT_REJECTED);
    t.game->boot();
    uint32_t seconds = state(&t)->save.rtcSeconds;
    uint64_t clock = t.host.now;
    j.trainer[96] ^= 4;
    operate(&t, &j, DS_COLLECT, 15, VIEW_WALK_END);
    uint32_t elapsed = (t.host.now - clock) / 1000000;
    uint32_t advanced = state(&t)->save.rtcSeconds - seconds;
    assert((advanced == elapsed || advanced == elapsed + 1) &&
           "Gift collection advances local time without replacing it with console time");
    j.trainer[96] ^= 4;
    assert(state(&t)->flags.bits.hasPokemon && j.walk[0x8c + 132] == 0x19);
    t.game->boot();
    j.trainer[12] ^= 8;
    operate(&t, &j, DS_RETURN, 11, VIEW_IR_RESULT);
    j.trainer[12] ^= 8;
    t.game->boot();
    operate(&t, &j, DS_RETURN, 15, VIEW_WALK_END);
    assert(!memcmp(j.name, j.course, sizeof(j.name)));
    t.game->boot();
    assert(state(&t)->flags.bits.registered && !state(&t)->flags.bits.hasPokemon);
    if (packed)
        check_without_companion(&t);
    j.course[0] = 133;
    j.trainer[4] ^= 1;
    operate(&t, &j, DS_UPDATE, 15, VIEW_WALK_START);
    t.game->boot();
    assert(state(&t)->flags.bits.hasPokemon);
    t.game->copy(image);
    assert(!memcmp(image + 0x8f00, j.course, sizeof(j.course)));

    // The DS already closed. A damaged reset can leave it reporting
    // success with our local walk safely intact.
    t.joined = true;
    for (Fault f = RESET_SHORT; f <= RESET_KIND; ++f) {
        t.fault = f;
        t.injected = false;
        j.mode = DS_RESET;
        t.ds = (Hgss){.job = &j, .token = 0x81274893};
        enter(&t);
        assert(t.injected && t.ds.result == 15 && state(&t)->view == VIEW_IR_RESULT);
        t.game->boot();
        t.game->copy(before);
        assert(!memcmp(image, before, sizeof(image)) && "Accept only an intact console reset");
    }
    t.joined = packed;
    t.fault = CLEAN;
    operate(&t, &j, DS_RESET, 15, VIEW_HOME);
    assert(t.sent == 1 + 8 + 48 && "Return the factory ID on reset");
    t.game->boot();
    assert(!state(&t)->flags.bits.registered && !state(&t)->flags.bits.hasPokemon);
    t.injected = false;
    t.fault = RESET_LATE;
    operate(&t, &j, DS_SEND, 0, VIEW_IR_RESULT);
    assert(t.injected && "Only accept a reset instead of the status request");
    t.game->boot();
    t.fault = CLEAN;
    operate(&t, &j, DS_SEND, 15, VIEW_WALK_START);
}

// Import an existing, valid image. Fail both the idle reservation and
// the initial attempt. A retry without walking or editing can recover.
static void unavailable_storage(void) {
    TrialGame t;
    init(&t, 71, 800);
    HgssJob j;
    console_data(&j, 0x039926, false);
    t.quiet = true;
    operate(&t, &j, DS_SEND, 15, VIEW_WALK_START);
    assert(t.host.outcome == PW_IR_SAVED);
    uint8_t saved[65536], after[65536];
    t.game->copy(saved);
    t.host.fail_writes = true;
    t.game->init(&t.host, saved);
    unsigned sent = t.sent;
    enter(&t);
    assert(!t.host.storage_ready && t.host.storage_error && t.host.outcome == PW_IR_UNCHANGED &&
           t.host.result == IR_RESULT_CONNECTION_ERROR &&
           "Replace the previous report even if Connect failed before opening G5");
    t.game->copy(after);
    assert(sent == t.sent && !memcmp(after, saved, sizeof(saved)));
    t.host.fail_writes = false;
    assert(state(&t)->view == VIEW_IR_RESULT);
    t.game->step(0);
    t.game->step(CENTER);
    for (unsigned i = 0; i < 8; ++i)
        t.game->step(0);
    operate(&t, &j, DS_SEND, 4, VIEW_IR_RESULT);
    assert(t.host.storage_ready && !t.host.storage_error && t.host.outcome == PW_IR_UNCHANGED);
}

static void play_until_home(TrialGame *t) {
    unsigned before = t->host.frames;
    for (unsigned i = 0; i < 240 && state(t)->view != VIEW_HOME; i++)
        t->game->step(0);
    assert(state(t)->view == VIEW_HOME && t->host.frames > before);
}

static void check_meeting(bool lead, bool lost) {
    TrialGame t;
    init(&t, 33, 5000);
    HgssJob j;
    console_data(&j, 0x9a16, true);
    operate(&t, &j, DS_SEND, 15, VIEW_WALK_START);
    play_until_home(&t);
    uint8_t before[65536], after[65536];
    t.game->copy(before);
    for (unsigned i = 0; i < 10; ++i)
        memset(before + 0xde24 + i * 548, 81 + i, 548);
    t.game->init(&t.host, before);
    Walker w;
    provision(&w, 44, WALKER_SSU);
    w.storage.program = 5000 * GRID_PER_US;
    w.image[0x8f00 + 140 + 16] = 108;
    w.state.dailySteps = 101;
    w.state.hourSteps = 11;
    t.other = &w;
    t.lead = lead;
    t.drop_finish = lost;
    enter(&t);
    if (state(&t)->irResult != (lost ? IR_RESULT_CONNECTION_ERROR : IR_RESULT_NONE))
        fprintf(stderr, "peer %d lost %d result %u w %u cmd %02x turns %u\n", lead, lost,
                state(&t)->irResult, w.state.irResult, w.tx.wire[0] ^ 0xaa, t.heard);
    assert(t.attempts == 1 && state(&t)->view == (lost ? VIEW_IR_RESULT : VIEW_PEER));
    assert(w.done && w.state.irResult == IR_RESULT_NONE);
    assert(t.host.outcome == (lost ? PW_IR_CHECK_PARTNER : PW_IR_SAVED) &&
           "A missing final response leaves the peer's reward possible");
    assert(!memcmp(w.image + 0xde24, j.record, sizeof(j.record)));
    assert(w.image[0xce80 + 0x8c + 132] == 9); // Higher step total, even index.
    assert(w.image[0xce80 + 72] == 108);
    verify_result(visitor_outcome(w.image, before));
    if (!lost)
        play_until_home(&t);
    t.game->boot();
    t.game->copy(after);
    if (!lost) {
        verify_result(meeting_outcome(before, after, w.image));
        after[0xf410] ^= 4;
        assert(meeting_outcome(before, after, w.image) &&
               "Detect wrong artwork with valid rewards");
        after[0xf410] ^= 4;
        assert(!memcmp(after + 0xf6c0, "\0\0\0\x65\0\x0b", 6));
        assert(after[0xce80 + 72] == 109 && after[0xce80 + 76] == 0);
        assert(after[0xce80 + 0x8c + 136 + 132] == 10);
    } else {
        assert(!memcmp(before + 0xb800, after + 0xb800, 0x4800));
    }
    unsigned longest = t.max_turn;
    w.now = w.storage.ready = 0;
    t.drop_finish = false;
    enter(&t);
    assert(state(&t)->irResult == IR_RESULT_PEER_ALREADY_SEEN);
    assert(w.done && w.state.irResult == IR_RESULT_PEER_ALREADY_SEEN);
    t.game->boot();
    t.game->copy(before);
    assert(!memcmp(before + 0xb800, after + 0xb800, 0x4800));
    printf("Game %s peer %s, slow-flash max reply %u us, rematch suppressed\n",
           lead ? "leads" : "follows", lost ? "lost confirmation" : "reward", longest);
    t.other = NULL;
    operate(&t, &j, DS_COLLECT, 15, VIEW_WALK_END);
    assert(j.walk[72] == (lost ? 0 : 109));
    if (!lost)
        assert(!memcmp(j.friends, w.image + 0xcc00, 548));
    play_until_home(&t);
    operate(&t, &j, DS_RETURN, 15, VIEW_WALK_END);
    assert(!j.walk[72] && "Never collect a gift twice");
    play_until_home(&t);
}

// In Send and Update the console needs the echo. Collect and Return
// finish on the DS before our acknowledgement. Lose each side of that
// conversation separately and compare both participants.
static void lost_console(DsMode mode, Fault fault) {
    TrialGame t;
    HgssJob j;
    init(&t, 0x6b, 800);
    t.quiet = true;
    t.joined = true;
    console_data(&j, 0x5317eac3, true);
    if (mode != DS_SEND) {
        operate(&t, &j, DS_SEND, 15, VIEW_WALK_START);
        t.game->boot();
    }
    if (mode == DS_UPDATE) {
        operate(&t, &j, DS_RETURN, 15, VIEW_WALK_END);
        t.game->boot();
    }
    uint8_t before[65536], after[65536];
    t.game->copy(before);
    t.fault = fault;
    j.mode = mode;
    t.ds = (Hgss){.job = &j, .token = 0x391054b2};
    enter(&t);
    assert(t.injected && !t.ds.errors);
    bool partner = mode == DS_RETURN || mode == DS_COLLECT;
    assert(t.ds.result == (partner ? 15 : 0));
    t.game->boot();
    t.game->copy(after);
    verify_result(console_received(&j, before));
    if (fault == NO_CLOSE) {
        assert(t.host.outcome == (partner ? PW_IR_CHECK_PARTNER : PW_IR_UNCHANGED));
        assert(!memcmp(before, after, sizeof(before)));
    } else {
        assert(t.host.outcome == PW_IR_REPLY_FAILED);
        verify_result(console_outcome(&j, before, after));
    }
}

// Same two saves and handshake phase in every case. A byte swap with
// the same word sum, a missing prefix, or an extra probe must be visible.
static void check_observer(void) {
    Traffic t = {0};
    uint8_t tx[] = {0x56, 1, 2, 3, 4}, rx[] = {0x56, 9, 8};
    observe_bytes(&t.received, tx + 1, 4);
    observe_bytes(&t.sent, rx, 3);
    assert(!transfer_error(NULL, IR_PHASE_INITIATOR, &t, NULL, tx, 5, rx, 3));
    assert(transfer_error(NULL, IR_PHASE_INITIATOR, &t, NULL, tx, 5, rx + 1, 2));
    assert(transfer_error(NULL, IR_PHASE_INITIATOR, &t, NULL, tx, 5, rx, 2));
    assert(transfer_error(NULL, IR_PHASE_INITIATOR, &t, NULL, tx + 1, 4, rx, 3));
    tx[1] = 3;
    tx[2] = 4;
    tx[3] = 1;
    tx[4] = 2;
    assert(transfer_error(NULL, IR_PHASE_INITIATOR, &t, NULL, tx, 5, rx, 3));
}

static bool expect_probe(void *arg, const uint8_t *wire, unsigned n) {
    TrialGame *t = arg;
    ++t->attempts;
    assert(n == 1 && wire[0] == 0x56 && "Only answer a complete, intact walker reply after FC");
    return true;
}

static int bad_opening(void *arg, uint8_t *wire, unsigned timeout) {
    TrialGame *t = arg;
    if (t->heard++)
        return PW_IR_CANCELLED;
    t->host.now += 1100;
    // A real probe followed by either the wrong speaker or a damaged reply.
    memset(wire, 0xaa, 9);
    wire[0] ^= 0xfc;
    wire[1] ^= 0xfa;
    wire[2] ^= t->fault == BAD_SUM ? 2 : 1;
    reseal(wire + 1, 8);
    if (t->fault == BAD_SUM)
        wire[8] ^= 1;
    return 9;
}

static void reject_joined_reply(Fault fault) {
    TrialGame t;
    init(&t, 33, 800);
    t.fault = fault;
    t.host.receive = bad_opening;
    t.host.send = expect_probe;
    enter(&t);
    assert(t.attempts == 1 && t.host.outcome == PW_IR_UNCHANGED &&
           "Reopen the same listen after a malformed reply and honour cancellation");
}

typedef struct {
    TrialGame t;
    unsigned spacing[20];
    uint32_t uptime, random;
    int noise;
} Search;

static bool start_search(void *arg) {
    Search *s = arg;
    assert(s->t.host.now < s->uptime);
    s->t.host.now = s->uptime;
    s->random = state(&s->t)->randomState;
    return start(&s->t);
}

static int distraction(void *arg, uint8_t *wire, unsigned timeout) {
    Search *s = arg;
    TrialGame *t = &s->t;
    unsigned i = t->attempts - 1;
    assert(i < 20 && timeout && "Stop after twenty inactivity periods");
    unsigned *elapsed = &s->spacing[i];
    if (!*elapsed)
        assert(timeout >= 97656 && "Allow a full watch timeout for every probe");
    unsigned delay = timeout < 17000 || !s->noise ? timeout : 17000;
    *elapsed += delay;
    t->host.now += delay;
    wire[0] = 0x57;
    return delay == timeout ? 0 : s->noise;
}

static Search search(int noise, unsigned id, uint32_t uptime) {
    Search s = {.noise = noise, .uptime = uptime};
    TrialGame *t = &s.t;
    init(t, 33, 800); // Identical saved game before choosing the physical unit.
    t->host.id = id;
    t->host.context = &s;
    t->host.start = start_search;
    t->host.receive = distraction;
    t->host.send = expect_probe;
    enter(t);
    unsigned expected = noise > 0 ? IR_RESULT_CONNECTION_ERROR : IR_RESULT_NO_RESPONSE;
    assert(t->attempts == 20 && state(t)->view == VIEW_IR_RESULT &&
           state(t)->irResult == expected && t->host.outcome == PW_IR_UNCHANGED &&
           "Count idle periods, and distinguish a received byte from a rejected trigger");
    unsigned duration = 0;
    for (unsigned i = 0; i < 20; i++) {
        assert(s.spacing[i] >= 97656 && "Give a late partner time to answer each probe");
        duration += s.spacing[i];
    }
    assert(duration <= 20 * 97687 + 19 * 43946 + 97687 &&
           "Bound the search even under continuous unrelated traffic");
    if (noise > 0)
        assert(s.spacing[0] > 142000 && "Let unrelated bytes refresh the watch clock");
    return s;
}

static void check_search(void) {
    // The players press together. Their local uptimes differ by 326 ms.
    // The mixed words 767820d8 and a9e820d8 share their low twenty bits.
    Search a = search(0, 33, 2200000), b = search(0, 44, 2525944);
    assert(a.random == b.random && "Exercise two copies of the same game state");
    assert(memcmp(a.spacing, b.spacing, 8 * sizeof(*a.spacing)) &&
           "Use every bit of the device and uptime mix to separate synchronized probes");
    Search electrical = search(PW_IR_INVALID, 33, 2200000);
    assert(!memcmp(a.spacing, electrical.spacing, sizeof(a.spacing)) &&
           "An electrical excursion alone must cost no extra probe or listening time");
    search(1, 33, 2200000);
}

// A walker received our probe and sent FA. Our F8 missed it. It is
// still searching when the beam opens fully 130 ms later.
static bool crossing_send(void *arg, const uint8_t *wire, unsigned n) {
    TrialGame *t = arg;
    if (!t->sent) {
        assert(n == 1 && wire[0] == 0x56);
    } else if (t->sent == 1) {
        assert(n == 8 && wire[0] == 0x52);
        memcpy(&t->ds.token, wire + 4, 4);
    } else {
        assert(t->sent == 9 && n == 8 && wire[0] == 0x50 &&
               !memcmp(wire + 4, &t->ds.token, 4) &&
               "Answer the fresh FC with the local token before accepting a session");
    }
    t->sent += n;
    return true;
}

static int crossing_receive(void *arg, uint8_t *wire, unsigned timeout) {
    TrialGame *t = arg;
    if (t->sent == 1) {
        memset(wire, 0x37, 8);
        wire[0] = 0xfa ^ 0xaa;
        wire[1] = 0x02 ^ 0xaa;
        reseal(wire, 8);
        t->host.now += 2000;
        return 8;
    }
    if (t->sent == 9) {
        assert(timeout > 130000 && "Listen through the walker's pause after a missed F8");
        t->host.now += 130000;
        wire[0] = 0xfc ^ 0xaa;
        return 1;
    }
    return PW_IR_CANCELLED;
}

static void check_crossing(void) {
    TrialGame t;
    init(&t, 33, 800);
    t.host.send = crossing_send;
    t.host.receive = crossing_receive;
    enter(&t);
    assert(t.sent == 17 && t.host.outcome == PW_IR_UNCHANGED &&
           "Keep the search open before status and leave the game untouched on cancel");
}

// A single spurious byte just before the cartridge's response, then
// an electrical excursion between its acknowledgement and first request.
static int distracted_console(void *arg, uint8_t *wire, unsigned timeout) {
    TrialGame *t = arg;
    if (!t->injected && t->ds.writes && t->heard < 2) {
        t->host.now += 1500;
        t->injected = true;
        wire[0] = 0xff;
        return t->heard ? PW_IR_INVALID : 1;
    }
    t->injected = false;
    return receive(t, wire, timeout);
}

static void keep_listening(void) {
    TrialGame t;
    init(&t, 33, 800);
    t.host.receive = distracted_console;
    HgssJob j;
    console_data(&j, 123, true);
    operate(&t, &j, DS_SEND, 15, VIEW_WALK_START);
    assert(state(&t)->flags.bits.registered && t.attempts == 1 &&
           "Listen through stray traffic without asking HGSS to send another reply");
}

void check_game(void) {
    check_search();
    check_crossing();
    keep_listening();
    reject_joined_reply(CLEAN);
    reject_joined_reply(BAD_SUM);
    check_observer();
    const DsMode modes[] = {DS_SEND, DS_UPDATE, DS_COLLECT, DS_RETURN};
    for (unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        lost_console(modes[i], NO_CLOSE);
        lost_console(modes[i], FAIL_RECEIPT);
    }
    unavailable_storage();
    check_meeting(false, false);
    check_meeting(true, false);
    check_meeting(true, true);
    check_console(false, 800);
    check_console(true, 5000);
}
