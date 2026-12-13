// Host boundary for the pinned Walker foreground task. A call owns the pw
// globals until it yields. Nothing in a walker refers to the other endpoint.
#include "walker.h"
#include "application/pw_storage.h"
#include "pokewalker_host.h"
#include "support/scratch.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Walker *active;
static int rx_byte;

static u16 counter(void) {
    return active->now / COUNT;
}

static void wait_counts(unsigned ticks) {
    if (ticks)
        active->now = (active->now / COUNT + ticks) * COUNT;
}

static void emit(u8 wire) {
    Burst *tx = &active->tx;
    if (!tx->size)
        tx->start = active->now;
    assert(tx->size < sizeof(tx->wire));
    tx->wire[tx->size++] = wire;
}

static void finish_transmit(void) {
    // Charge work such as checksum generation before the first TXD pulse.
    // Bare discovery probes do not pass through SendPacket.
    active->tx.start += active->packet_delay;
    active->now += active->packet_delay;
    active->now += (u32)ceil(active->tx.size * active->character_ticks);
    wait_counts(2);
    // The optical scheduler drains the separate UART at this time.
}

#pragma pack(push, 2)
#include "record_io.h"
#define IrComplete finish_walker
#include "src/support/ir.c"
#undef IrComplete
#pragma pack(pop)
_Static_assert(_Alignof(IrcHeader) <= 2, "Use the walker ABI for the in-place IR packet");

void pw_host_fault(const char *message) {
    fprintf(stderr, "%s\n", message);
    abort();
}

void DisplaySelectBank(u8 bank) {
    (void)bank;
}
void RtcSetTime(u32 seconds) {
    (void)seconds; // StatusApplyTime sets save.rtcSeconds before programming the RTC.
}
void EepromWritePage(uint address, u8 *source) {
    pw_eeprom_write_raw(address, source, EEPROM_PAGE_BYTES);
}

void WalkStartCommit(void);
void WalkEndClear(void);
void ClearWattsInventory(void);

// Run the same game actions as IrComplete, stopping before the cutscene.
void finish_walker(void) {
    active->disconnected = active->now;
    active->done = true;
    active->action = g_work.irc.work.completionAction;
    switch (active->action) {
    case IR_CMD_RESET_ALL:
        PersistentReset(RESET_KEEP_EVENTS, RESET_CLEAR_LIFETIME);
        break;
    case IR_CMD_WALK_START_COMMIT:
        g_state.save.elapsedHours = 0;
        WalkStartCommit();
        break;
    case IR_CMD_WALK_UPDATE_COMMIT:
        WalkStartCommit();
        EepromFill(EEPROM_EVENTS, EEPROM_EVENT_BYTES, 0);
        break;
    case IR_CMD_WALK_END_COMMIT:
        WalkEndClear();
        break;
    case IR_CMD_GIFT_COLLECTION_COMMIT:
        ClearWattsInventory();
        break;
    case IR_CMD_PEER_START:
        // The port has a separate scratch arena. Seed it from this unit's
        // overlapping H8 workspace before the only task that borrows it.
        ScratchReset();
        memcpy(ScratchAlloc(sizeof(ScratchStorage)), &g_work.motion.scratch,
               sizeof(ScratchStorage));
        PeerStoreHistory();
        PeerFinalize();
        break;
    default:
        assert(g_work.irc.work.completionAction == IR_ACTION_NONE);
    }
}

void provision(Walker *w, u8 id, StorageMode mode) {
    active = w;
    storage(w);
    memset(w, 0, sizeof(*w));
    w->character_ticks = CHAR_TIME;
    w->state.randomState = 0x56789abc + id;
    w->state.save.totalSteps = 0x012345;
    w->state.save.watts = 0x123;
    DeviceStatus status = {.registered = 1, .hasPokemon = 1};
    memset(status.deviceId, id, sizeof(status.deviceId));
    EepromMirrorWrite(EEPROM_ID_PRIMARY, EEPROM_ID_BACKUP, status.deviceId,
                      sizeof(status.deviceId));
    EepromMirrorWrite(EEPROM_STATUS_PRIMARY, EEPROM_STATUS_BACKUP, (u8 *)&status, sizeof(status));
    PeerRecords record = {0};
    memcpy(record.deviceId, status.deviceId, sizeof(status.deviceId));
    memset(record.trainerHouseData, id + 10, sizeof(record.trainerHouseData));
    record.trainerHouseData[2] ^= 1;
    EepromWrite(EEPROM_OWN_RECORDS, &record, sizeof(record));
    memset(w->image + EEPROM_COURSE + offsetof(CourseResources, pokemonImage), id,
           sizeof(((CourseResources *)0)->pokemonImage));
    Course course = {0};
    course.itemIdLe[9] = 100 + id; // Equal step totals, lowest tier.
    EepromWrite(EEPROM_COURSE, &course, sizeof(course));
    w->storage.serial = mode == WALKER_SSU;
}

void provision_new(Walker *w, u8 id) {
    provision(w, id, RAM_CONTROL);
    DeviceStatus blank = {.firmwareRevision = 2};
    memset(blank.deviceId, id, 40);
    EepromMirrorWrite(EEPROM_STATUS_PRIMARY, EEPROM_STATUS_BACKUP, (u8 *)&blank, sizeof(blank));
}

static void run(Walker *w, u32 now, int byte, void (*task)(void)) {
    assert(!w->done && now >= w->now);
    active = w;
    storage(w);
    w->now = now;
    w->tx.size = 0;
    rx_byte = byte;
    g_state = w->state;
    g_ui = w->ui;
    g_work = w->work;
    task();
    w->state = g_state;
    w->ui = g_ui;
    w->work = g_work;
}

void begin(Walker *w, u32 now) {
    w->done = false;
    w->action = IR_ACTION_NONE;
    run(w, now, NO_BYTE, IrBegin);
}

void poll_walker(Walker *w, u32 now, int byte) {
    run(w, now, byte, IrProtocolTick);
}
