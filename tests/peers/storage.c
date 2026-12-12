// Original H8 SSU traffic at the boundary of the game's logical operations.
// The host's endian conversions can split one write into several memcpy calls.
#include "walker.h"
#include <assert.h>
#include <math.h>
#include <string.h>

#define EepromWrite encode_write
#include "eeprom.c"
#undef EepromWrite

static Walker *owner;

void storage(Walker *w) {
    owner = w;
}

// RDSR streams a status byte at a time. Sample WIP at the end of each
// byte. PROGRAM runs in parallel with the foreground until the next poll.
static void transfer(Walker *w, unsigned address, size_t length, bool write) {
    Storage *s = &w->storage;
    if (!s->serial)
        return;
    double tick = w->character_ticks / 10; // 8 * (phi/4 divider) = 32 clocks
    do {
        unsigned room = EEPROM_PAGE_BYTES - (address & EEPROM_PAGE_OFFSET_MASK);
        unsigned n = write && length > room ? room : length;
        unsigned polls = 2;
        if (s->ready > w->now + polls * tick)
            polls = (unsigned)ceil((s->ready - w->now) / tick);
        unsigned bytes = polls + write + 3 + n; // status, WREN?, opcode, two address bytes
        w->now += (unsigned)ceil(bytes * tick);
        s->extra += polls - 2;
        s->bytes += bytes;
        if (write) {
            s->pages++;
            s->ready = w->now + s->program;
        }
        address += n;
        length -= n;
    } while (length);
}

void pw_host_eeprom_read(u16 address, void *out, size_t length) {
    assert(address + length <= sizeof(owner->image));
    transfer(owner, address, length, false);
    memcpy(out, owner->image + address, length);
}

bool pw_host_eeprom_write(u16 address, const void *bytes, size_t length) {
    assert(address + length <= sizeof(owner->image));
    transfer(owner, address, length, true);
    bool changed = memcmp(owner->image + address, bytes, length) != 0;
    memcpy(owner->image + address, bytes, length);
    return changed;
}

void EepromWrite(u16 address, void *bytes, u16 length) {
    if (length)
        transfer(owner, address, length, true);
    bool serial = owner->storage.serial;
    owner->storage.serial = false;
    encode_write(address, bytes, length);
    owner->storage.serial = serial;
}

void check_storage(void) {
    Walker w = {.character_ticks = CHAR_TIME, .storage = {.serial = true}};
    _Static_assert(EEPROM_PAGE_BYTES == 128 && GRID_HZ / SCI_BAUD == 64,
                   "Recompute SSU traffic from page size and SCI3 clock");
    storage(&w);
    u8 page[128] = {0};
    EepromRead(0, page, 128);
    assert(w.now == 133 * 64 && "Include RDSR, READ and both address bytes");
    EepromWrite(0, page, 128);
    assert(w.now == (133 + 134) * 64 && "Charge WREN once per page, even for equal data");
    w.storage.program = 10 * 64;
    u32 at = w.now;
    EepromWrite(127, page, 2);
    assert(w.now == at + (7 + 8 + 7) * 64 && w.storage.pages == 3 &&
           "Split at the physical page and poll only on the next operation");
    w.now += 9 * 64;
    EepromReadByte(0);
    assert(w.storage.extra == 8 && "Overlap internal programming with foreground work");
    w.storage.program = 0;
    EepromWrite(EEPROM_PEER_INFO, page, sizeof(PeerInfo));
    assert(w.storage.pages == 4 + ((EEPROM_PEER_INFO % 128 + sizeof(PeerInfo) - 1) / 128) &&
           "Count the game's write once, independent of native byte swaps");
    storage(NULL);
}
