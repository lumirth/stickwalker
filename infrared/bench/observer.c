#include "session.h"
#include <math.h>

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
