// Both players run the same foreground behind independent host ABIs.
// Each publishes how far its neighbour can run without missing light.
// Machine speed, thread scheduling and wall clock time play no role.
#include "visit.h"
#include "players.h"
#include "outcome.h"
#include "receiver.h"
#include "draw.h"
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LIMIT = 96 };
typedef struct {
    double begin, end;
    unsigned n;
    uint8_t bytes[PW_IR_CAPACITY];
} Message;
typedef struct {
    Span *pulse;
    unsigned count;
} Beam;
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    double through[2];
    unsigned published[2];
    Beam queue[2][LIMIT];
} Room;

struct Visitor {
    Room *room;
    Fixture fixture;
    Service service;
    double safe, rate;
    unsigned seen, sent, received;
    Message tx[LIMIT], rx[LIMIT];
    unsigned missed;
    Score score;
    uint8_t before[65536], after[65536];
};

static void threaded(int error) {
    if (error) {
        fprintf(stderr, "Cannot synchronize the two visitors: %s\n", strerror(error));
        abort();
    }
}

static void publish(Room *r, unsigned me, double promise) {
    assert(promise >= r->through[me] && "Never send light into the other Stick's past");
    if (promise > r->through[me]) {
        r->through[me] = promise;
        threaded(pthread_cond_signal(&r->changed));
    }
}

// While listening, no new train can begin until at least dispatch time
// after this sample. Calibration during a send gets no such head start.
// Simultaneous starts share the boundary, leaving both integrals intact.
void reach(Visitor *v, Port *p, uint64_t tick, uint64_t earliest) {
    double now = tick / v->rate;
    if (now <= v->safe)
        return;
    unsigned me = v->fixture.right, other = me ^ 1;
    Room *r = v->room;
    threaded(pthread_mutex_lock(&r->lock));
    publish(r, me, earliest / v->rate);
    while (r->through[other] < now)
        threaded(pthread_cond_wait(&r->changed, &r->lock));
    v->safe = r->through[other];
    while (v->seen < r->published[other]) {
        Beam *b = &r->queue[other][v->seen++];
        port_illuminate(p, b->pulse, b->count);
        free(b->pulse);
        b->pulse = NULL;
    }
    threaded(pthread_mutex_unlock(&r->lock));
}

void shine(Visitor *v, const Port *source, const uint8_t *wire, unsigned n) {
    unsigned count;
    const Span *pulses = port_emission(source, &count);
    assert(count && v->sent < LIMIT && n <= PW_IR_CAPACITY);
    Span *light = malloc(count * sizeof(*light));
    assert(light);
    memcpy(light, pulses, count * sizeof(*light));
    unsigned me = v->fixture.right;
    Room *r = v->room;
    threaded(pthread_mutex_lock(&r->lock));
    assert(r->through[me] <= pulses[0].start && "Preserve causality across an early turn");
    r->queue[me][r->published[me]++] = (Beam){light, count};
    threaded(pthread_mutex_unlock(&r->lock));

    // A separate ledger lets the observer check publication, even for
    // bytes that never passed a checksum or reached a save.
    Message *m = &v->tx[v->sent++];
    *m = (Message){pulses[0].start, pulses[count - 1].end, n};
    memcpy(m->bytes, wire, n);
}

void heard(Visitor *v, uint64_t begin, uint64_t end, const uint8_t *wire, unsigned n) {
    assert(v->received < LIMIT && n <= PW_IR_CAPACITY);
    Message *m = &v->rx[v->received++];
    *m = (Message){begin / v->rate, end / v->rate, n};
    memcpy(m->bytes, wire, n);
}

static void *visit(void *arg) {
    Visitor *v = arg;
    Fixture *f = &v->fixture;
    v->rate = 240 * (1 + (f->right ? f->path.drift : -f->path.drift));
    v->score = play_meeting(v, f, v->service, v->before, v->after);
    Room *r = v->room;
    threaded(pthread_mutex_lock(&r->lock));
    publish(r, f->right, INFINITY);
    threaded(pthread_mutex_unlock(&r->lock));
    return NULL;
}

static void observe(Visitor *me, const Visitor *other) {
    unsigned j = 0;
    for (unsigned i = 0; i < me->received; ++i) {
        Message *rx = &me->rx[i];
        while (j < other->sent && other->tx[j].end <= rx->begin)
            me->missed += other->tx[j++].n > 1;
        const Message *tx = &other->tx[j];
        if (j == other->sent || tx->end > rx->end || tx->n != rx->n ||
            memcmp(rx->bytes, tx->bytes, tx->n)) {
            ++me->score.wrong;
        } else {
            ++j;
        }
    }
    while (j < other->sent)
        me->missed += other->tx[j++].n > 1;
    if (me->score.accepted) {
        const char *error = visit_outcome(me->before, me->after, other->before);
        if (error) {
            fprintf(stderr, "Stick %u retained incorrect data: %s\n", me->fixture.right, error);
            abort();
        }
    }
}

static void together(Visitor *v) {
    Room room = {.lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};
    for (unsigned i = 0; i < 2; ++i) {
        v[i].room = &room;
        game_instance(i);
    }
    pthread_t thread;
    pthread_attr_t attr;
    threaded(pthread_attr_init(&attr));
    threaded(pthread_attr_setstacksize(&attr, 8 << 20));
    threaded(pthread_create(&thread, &attr, visit, &v[1]));
    threaded(pthread_attr_destroy(&attr));
    visit(&v[0]);
    threaded(pthread_join(thread, NULL));
    for (unsigned i = 0; i < 2; ++i) {
        observe(&v[i], &v[i ^ 1]);
        // From the successful handshake, a visit is 26 whole writes
        // in each direction. Match their contents and order even after
        // a long search with unrelated traffic.
        if (v[0].score.accepted && v[1].score.accepted) {
            Visitor *tx = &v[i], *rx = &v[i ^ 1];
            assert(tx->sent >= 26 && rx->received >= 26);
            for (unsigned k = 1; k <= 26; ++k) {
                const Message *a = &tx->tx[tx->sent - k], *b = &rx->rx[rx->received - k];
                assert(a->n == b->n && !memcmp(a->bytes, b->bytes, a->n) &&
                       "Deliver the successful handshake and every game message intact");
            }
        }
        for (unsigned j = 0; j < room.published[i]; ++j)
            free(room.queue[i][j].pulse);
    }
    threaded(pthread_cond_destroy(&room.changed));
    threaded(pthread_mutex_destroy(&room.lock));
}

void visits(unsigned first, unsigned count, const char *cost, Conditions scene,
            bool mounted) {
    puts("trial,price,cm,x,y,yaw,dc,drift,stagger,original,original_extra,original_ms,"
         "left,right,probes,wrong,invalid,request_ms,elapsed_ms,tx_left,tx_right,g5_left,g5_right,rx_"
         "left,rx_right,missed,original_request_ms,reply_us,partner_trial,pf_left,pf_right");
    unsigned losses = 0;
    Service s = prices(schedule_for(cost));
    unsigned trials = count * (mounted ? 2 : 1);
    for (unsigned step = 0; step < trials; step++) {
        unsigned i = first + step % count;
        bool reverse = mounted ? step >= count : right_first(i);
        Visitor *v = calloc(2, sizeof(*v));
        assert(v);
        Fixture a = draw(i, false, false, scene);
        unsigned partner = partner_index(i);
        Fixture b = draw(partner, true, false, scene);
        if (mounted) {
            a.path = placement(i - first);
            a.path.program_us = 5000;
            a.path.mount = trimmed;
            a.intensity = b.intensity = fixture().intensity;
        }
        // Positive stagger puts the left player on air first. On the
        // reference placements change only the order of arrivals.
        if (!scene.scheduled && reverse) {
            a.launch += a.path.stagger;
            a.path.stagger = -a.path.stagger;
        }
        b.launch = a.launch;
        b.path = a.path;
        v[0].fixture = a;
        v[1].fixture = b;
        v[0].service = v[1].service = s;
        if (!mounted) {
            for (unsigned side = 0; side < 2; ++side) {
                // Independent phase against a 1 ms tick and flash
                // service on the two boards, fixed for the exchange.
                v[side].service.dispatch_us = 400 + 1000 * radical(i, side ? 13 : 19);
                v[side].service.program_us = 800 + 4200 * radical(i, side ? 23 : 29);
            }
        }
        start_walk(v[0].before, a.seed, 33);
        start_walk(v[1].before, b.seed, 44);
        Result control = original_visit(&a, v[0].before, v[1].before);
        together(v);
        Score l = v[0].score, r = v[1].score;
        unsigned probes = l.probes + r.probes, wrong = l.wrong + r.wrong;
        unsigned invalid = l.invalid + r.invalid;
        double end = fmax(l.elapsed_us, r.elapsed_us);
        Trial t = a.path;
        printf("%u,%s,%.3f,%.3f,%.3f,%.3f,%g,%.5f,%.3f,%u,%u,%.3f,%u,%u,%u,%u,%u,%.3f,%.3f,"
               "%u,%u,%.3f,%.3f,%u,%u,%u,%.3f,%u,%u,%.3f,%.3f\n",
               i, cost, t.cm, t.lateral, t.height, t.yaw, t.dc, t.drift, t.stagger,
               control.complete, control.retries, control.elapsed / 1e3, l.accepted, r.accepted,
               probes, wrong, invalid, fmax(l.request_us, r.request_us) / 1e3, end / 1e3, l.tx,
               r.tx, irradiance(optical_path(t, 1, 3), b.intensity),
               irradiance(optical_path(t, 0, 3), a.intensity), v[0].received, v[1].received,
               v[0].missed + v[1].missed, control.linked / 1e3,
               l.response_us > r.response_us ? l.response_us : r.response_us,
               partner, a.board.diode.fixed_pf, b.board.diode.fixed_pf);
        fflush(stdout);
        // Each game sends a probe and 26 messages. The later player
        // arrives after its partner's probe, then hears every message.
        bool clean = l.accepted && r.accepted && probes == 2 && !wrong && !invalid && l.tx == 27 &&
                     r.tx == 27 && v[reverse].received == 27 && v[!reverse].received == 26 &&
                     !v[0].missed && !v[1].missed;
        if (scene.scheduled || scene.moving)
            losses += control.complete && !(l.accepted && r.accepted);
        else
            losses += control.complete && !control.retries && !clean;
        if (mounted)
            assert(control.complete && !control.retries && clean &&
                   "Match both original walkers in one exchange on two mounted Sticks");
        free(v);
    }
    fprintf(stderr, "%u losses against %s originals in %u meetings.\n", losses,
            scene.scheduled || scene.moving ? "searching" : "first-attempt", trials);
}
