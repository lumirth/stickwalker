#include "save.h"

#include <string.h>

#include "esp_attr.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "pokewalker_host.h"

enum {
    SECTOR = 4096,
    BLOCK = 65536,
    BANK_SIZE = 14 * BLOCK,
    BANK0 = BLOCK,
    LOG_START = SECTOR + EEPROM_SIZE,
    BANK_MAGIC = 0x364b5753,
    RECORD_MAGIC = 0x36525753,
    ZERO_FILL = 0x8000,
    MAX_SPAN = 0x7fff,
    RECORD_BYTES = EEPROM_SIZE + 3 * 4,
};

typedef struct {
    uint32_t generation;
    PwRuntimeState runtime;
    uint32_t crc;
    uint32_t magic;
} BankHeader;

typedef struct {
    uint32_t magic;
    uint32_t bytes;
    PwRuntimeState runtime;
    uint32_t crc;
} Record;

typedef struct {
    uint16_t address;
    uint16_t length; // ZERO_FILL marks a span without a literal payload.
} Span;

typedef struct {
    uint32_t generation;
    uint32_t position;
    PwRuntimeState runtime;
    uint32_t crc;
} Retained;

static struct {
    size_t base;
    size_t tail;
    size_t erased;
    size_t published;
    size_t spare, copied;
    bool dirty;
    uint32_t generation;
    PwRuntimeState runtime;
    PwRuntimeState saved_runtime;
    bool mounted;
    bool editing, linking;
    bool failed;
} store;
static const esp_partition_t *partition;
static RTC_NOINIT_ATTR Retained retained;
static uint8_t eeprom[EEPROM_SIZE];
// One bit would suffice; byte flags keep range merging simple.
static uint8_t dirty_ranges[EEPROM_SIZE / 128];
static struct {
    uint8_t start[EEPROM_SIZE / 128], end[EEPROM_SIZE / 128];
    size_t bytes, buffered;
    uint32_t sum;
} pending;
static Record record;
static uint8_t block_check[SECTOR];

_Static_assert(sizeof(BankHeader) == 72, "Bank header layout");
_Static_assert(sizeof(Record) == 72, "Record layout");
_Static_assert(BANK0 + 2 * BANK_SIZE <= 0x1f0000, "walker2 partition layout");

static uint32_t crc(uint32_t seed, const void *data, size_t length) {
    return esp_rom_crc32_le(seed, data, length);
}

static bool is_erased(const void *data, size_t length) {
    const uint8_t *bytes = data;
    for (size_t i = 0; i < length; ++i) {
        if (bytes[i] != 0xff) {
            return false;
        }
    }
    return true;
}

static bool read_at(size_t at, void *data, size_t length) {
    return esp_partition_read(partition, at, data, length) == ESP_OK;
}

typedef enum { FAILED, MORE, READY } Progress;

// A whole log block must be clean before anything can be published in
// it. Background work yields after one sector erase. On first migration
// or an explicit save, the driver can erase a whole block at once.
static Progress clear_until(size_t base, size_t *at, size_t end, bool background) {
    while (*at < end) {
        if (!read_at(base + *at, block_check, SECTOR)) return FAILED;
        if (!is_erased(block_check, SECTOR)) {
            size_t n = background ? SECTOR : BLOCK;
            // A foreground request may interrupt a partial sweep. No
            // prefix of this block has been handed to the log yet.
            if (!background) *at &= ~(BLOCK - 1);
            if (esp_partition_erase_range(partition, base + *at, n) != ESP_OK)
                return FAILED;
            *at += n;
            if (background) return MORE;
        } else {
            *at += SECTOR;
        }
    }
    return READY;
}

static bool write_at(size_t at, const void *data, size_t length) {
    return esp_partition_write(partition, at, data, length) == ESP_OK;
}

static bool retire_import(void) {
    // Erased bytes would look like a new walker if its banks became unreadable.
    uint32_t signature;
    const uint32_t consumed = 0;
    return read_at(0, &signature, sizeof(signature)) &&
           (signature == consumed || write_at(0, &consumed, sizeof(consumed)));
}

static bool has_bank_header(void) {
    // Earlier saves placed their bank headers one sector later.
    // A torn SWK6 write can have a higher version byte; its import is still valid.
    for (size_t base = BANK0; base <= BANK0 + BANK_SIZE; base += BANK_SIZE) {
        for (size_t offset = 0; offset <= SECTOR; offset += SECTOR) {
            uint8_t magic[4];
            if (!read_at(base + offset + offsetof(BankHeader, magic), magic, sizeof(magic)) ||
                (!memcmp(magic, "SWK", 3) && magic[3] >= '0' && magic[3] <= '6')) {
                return true;
            }
        }
    }
    return false;
}

// Only a successful read can establish that a bank or record is invalid.
typedef enum { IO_ERROR, INVALID, VALID } ReadResult;

static ReadResult select_bank(void) {
    BankHeader a, b;
    if (!read_at(BANK0, &a, sizeof(a)) ||
        !read_at(BANK0 + BANK_SIZE, &b, sizeof(b))) return IO_ERROR;

    bool b_first = b.generation > a.generation;
    for (unsigned i = 0; i < 2; ++i) {
        bool second = i ? !b_first : b_first;
        BankHeader *header = second ? &b : &a;
        if (header->magic != BANK_MAGIC) continue;
        size_t base = second ? BANK0 + BANK_SIZE : BANK0;
        if (!read_at(base + SECTOR, eeprom, EEPROM_SIZE)) return IO_ERROR;
        uint32_t sum = crc(0, header, offsetof(BankHeader, crc));
        if (header->crc != crc(sum, eeprom, EEPROM_SIZE)) continue;
        store.base = base;
        store.generation = header->generation;
        store.runtime = header->runtime;
        return VALID;
    }
    return INVALID;
}

static void remember_commit(void) {
    memset(dirty_ranges, 0, sizeof(dirty_ranges));
    store.saved_runtime = store.runtime;
    store.published = store.tail;
    store.dirty = false;
    Retained next = {store.generation, store.published, store.runtime, 0};
    next.crc = crc(0, &next, offsetof(Retained, crc));
    retained = next;
}

// The other bank stays private until its header lands. On cancellation
// we can rebuild it between foreground updates, even on a slow flash.
static Progress publish_bank(size_t base, bool background) {
    Progress p = clear_until(base, &store.spare, 2 * BLOCK, background);
    if (p != READY) return p;
    size_t batch = background ? 256 : SECTOR;
    while (store.copied < EEPROM_SIZE) {
        // The timer, steps and their mirrors live in the first sector.
        // Copy them last so ordinary checkpoints can resume this work.
        size_t n = batch - store.copied % batch;
        size_t offset = EEPROM_SIZE - store.copied - n;
        bool skip = is_erased(eeprom + offset, n);
        if (!skip && !write_at(base + SECTOR + offset, eeprom + offset, n)) {
            store.spare = store.copied = 0;
            return FAILED;
        }
        store.copied += n;
        if (!skip && background) return MORE;
    }
    store.spare = store.copied = 0;
    BankHeader header = {
        .generation = store.generation + 1, .runtime = store.runtime, .magic = BANK_MAGIC};
    header.crc = crc(crc(0, &header, offsetof(BankHeader, crc)), eeprom, EEPROM_SIZE);
    if (!write_at(base, &header, offsetof(BankHeader, magic)) ||
        !write_at(base + offsetof(BankHeader, magic), &header.magic, sizeof(header.magic))) {
        return FAILED;
    }
    store.base = base;
    store.generation = header.generation;
    store.tail = LOG_START;
    store.erased = 2 * BLOCK;
    remember_commit();
    return retire_import() ? READY : FAILED;
}

static ReadResult read_spans(size_t payload, bool apply) {
    size_t at = 0;
    while (at < record.bytes) {
        Span span;
        if (at + sizeof(span) > record.bytes) return INVALID;
        if (!read_at(payload + at, &span, sizeof(span))) return IO_ERROR;
        at += sizeof(span);
        size_t length = span.length & MAX_SPAN;
        bool zero = span.length & ZERO_FILL;
        if (!length || span.address + length > EEPROM_SIZE ||
            (!zero && at + length > record.bytes)) return INVALID;
        if (apply) {
            if (zero) memset(eeprom + span.address, 0, length);
            else if (!read_at(payload + at, eeprom + span.address, length)) return IO_ERROR;
        }
        if (!zero) at += length;
    }
    return VALID;
}

static ReadResult validate_record(size_t payload) {
    uint32_t sum = crc(0, &record, offsetof(Record, crc));
    for (size_t at = 0; at < record.bytes;) {
        size_t count = record.bytes - at;
        if (count > sizeof(block_check)) count = sizeof(block_check);
        if (!read_at(payload + at, block_check, count)) return IO_ERROR;
        sum = crc(sum, block_check, count);
        at += count;
    }
    return sum == record.crc ? read_spans(payload, false) : INVALID;
}

static bool load_log(void) {
    size_t at = LOG_START;
    store.published = at;
    while (at + sizeof(Record) <= BANK_SIZE) {
        if (!read_at(store.base + at, &record, sizeof(Record))) {
            return false;
        }
        if (is_erased(&record, sizeof(Record))) {
            break;
        }
        if (record.magic != RECORD_MAGIC || record.bytes > RECORD_BYTES ||
            at + sizeof(Record) + record.bytes > BANK_SIZE) {
            at = BANK_SIZE;
            break;
        }
        size_t payload = store.base + at + sizeof(Record);
        ReadResult result = validate_record(payload);
        if (result == IO_ERROR) return false;
        if (result == INVALID) {
            at = BANK_SIZE; // A torn record cannot be overwritten without erasing.
            break;
        }
        if (read_spans(payload, true) != VALID) return false;
        store.runtime = record.runtime;
        at += sizeof(Record) + record.bytes;
        store.published = at;
    }
    memset(dirty_ranges, 0, sizeof(dirty_ranges));
    store.tail = at;
    store.erased = (at + BLOCK - 1) & ~(BLOCK - 1);
    return true;
}

static bool mount(void) {
    ReadResult bank = select_bank();
    if (bank == IO_ERROR) return false;
    if (bank == INVALID) {
        if (has_bank_header() || !read_at(0, eeprom, EEPROM_SIZE) ||
            (memcmp(eeprom, "nintendo", 8) && !is_erased(eeprom, EEPROM_SIZE))) {
            return false;
        }
        store.tail = BANK_SIZE;
        store.erased = BANK_SIZE;
        remember_commit();
        return true;
    }
    if (!load_log()) {
        return false;
    }
    if (esp_reset_reason() != ESP_RST_POWERON && retained.generation == store.generation &&
        retained.position == store.published &&
        retained.crc == crc(0, &retained, offsetof(Retained, crc))) {
        store.runtime = retained.runtime;
    }
    store.saved_runtime = store.runtime;
    return retire_import();
}

bool save_open(void) {
    partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x41, "walker2");
    memset(&store, 0, sizeof(store));
    store.mounted = partition && mount();
    return store.mounted;
}

static size_t next_bank(void) {
    return store.generation && store.base == BANK0 ? BANK0 + BANK_SIZE : BANK0;
}

// Only erase whole blocks beyond the committed tail of the current bank.
static Progress reserve_log(size_t end, bool background) {
    size_t limit = (end + BLOCK - 1) & ~(BLOCK - 1);
    return clear_until(store.base, &store.erased, limit, background);
}

static bool next_span(size_t *cursor, Span *span) {
    size_t at = *cursor;
    while (at < EEPROM_SIZE && !dirty_ranges[at / 128]) at = (at / 128 + 1) * 128;
    if (at >= EEPROM_SIZE) return false;
    size_t first = at;
    while (at < EEPROM_SIZE && dirty_ranges[at / 128] && at - first < MAX_SPAN) ++at;
    *span = (Span){first, at - first};
    *cursor = at;
    return true;
}

static size_t changed_bytes(void) {
    size_t cursor = 0, bytes = 0;
    Span span;
    while (next_span(&cursor, &span)) bytes += sizeof(span) + span.length;
    return bytes;
}

bool save_begin_import(bool recovery) {
    if (!partition || store.editing) return false;
    if (recovery) {
        // A replacement must leave the most recent readable bank intact.
        memset(&store, 0, sizeof(store));
        if (select_bank() == IO_ERROR) return false;
        memset(dirty_ranges, 0, sizeof(dirty_ranges));
        store.tail = BANK_SIZE;
    } else if (!store.mounted || store.dirty || store.failed) {
        return false;
    }
    store.editing = true;
    return true;
}

static bool commit(void) {
    size_t bytes = changed_bytes();
    size_t end = store.tail + sizeof(Record) + bytes + sizeof(Record);
    if (store.failed || !store.generation || end > BANK_SIZE) {
        return publish_bank(next_bank(), false) == READY;
    }
    if (reserve_log(end, false) != READY) return false;
    record = (Record){.magic = RECORD_MAGIC, .bytes = bytes, .runtime = store.runtime};
    size_t cursor = 0;
    Span span;
    record.crc = crc(0, &record, offsetof(Record, crc));
    while (next_span(&cursor, &span)) {
        record.crc = crc(record.crc, &span, sizeof(span));
        record.crc = crc(record.crc, eeprom + span.address, span.length);
    }
    size_t at = store.base + store.tail;
    if (!write_at(at, &record, sizeof(record))) return false;
    at += sizeof(record);
    cursor = 0;
    while (next_span(&cursor, &span)) {
        if (!write_at(at, &span, sizeof(span)) ||
            !write_at(at + sizeof(span), eeprom + span.address, span.length)) return false;
        at += sizeof(span) + span.length;
    }
    store.tail += sizeof(Record) + bytes;
    remember_commit();
    return true;
}

bool save_commit(void) {
    if (!store.mounted || store.editing) return false;
    // A failed write can leave a partially programmed tail. Retry from RAM
    // in the other bank instead of appending to that tail.
    store.failed = !commit();
    return !store.failed;
}

bool save_cancel_import(void) {
    if (!store.editing || store.linking) return false;
    store.editing = false;
    if (!store.mounted) return true; // Already in recovery. No game to resume.
    PwRuntimeState runtime = store.saved_runtime;
    uint32_t generation = store.generation;
    size_t position = store.published;
    if (!save_open()) return false;
    // An I/O failure may have been reported after a complete write. Never
    // resume the old game over a different committed image.
    if (store.generation != generation || store.published != position) {
        store.mounted = false;
        return false;
    }
    store.runtime = store.saved_runtime = runtime;
    return true;
}

bool save_finish_import(void) {
    if (!store.editing || store.linking) return false;
    store.runtime = (PwRuntimeState){0};
    if (!commit()) {
        if (!save_cancel_import()) pw_host_fault("Could not reload the save after import failure");
        return false;
    }
    store.editing = false;
    store.mounted = true;
    return true;
}

// Keep a full transaction and the two mirror pages for an ordinary
// progress checkpoint available before discovery. Migration, rotation
// and pre-erasing a log block can each outlast the other player's wait.
static Progress prepare_log(bool idle) {
    size_t reserve = RECORD_BYTES + 2 * sizeof(Record);
    if (idle) reserve += sizeof(Record) + 2 * (sizeof(Span) + 128);
    bool background = idle && store.generation;
    if (!store.generation || store.tail + reserve > BANK_SIZE) {
        Progress p = publish_bank(next_bank(), background);
        if (p != READY) return p;
        if (background) return MORE;
    }
    return reserve_log(store.tail + reserve, background);
}

bool save_maintain(void) {
    if (!store.mounted || store.editing || store.dirty || store.failed) return false;
    Progress p = prepare_log(true);
    store.failed = p == FAILED; // Leave the current game readable. A save retries from RAM.
    return p == MORE;
}

// During Connect the game borrows the working image, just as it does for
// an import. Append spans while waiting for each turn to finish. Until the
// final length is programmed the entire record is an invalid tail. A reset
// therefore replays either the prior game or the entire new one.
bool pw_host_exchange_begin(void) {
    if (!store.mounted || store.editing || store.dirty) return false;
    // A one-off error during background reservation must be recoverable
    // even on a pristine walker with no steps or other pending changes.
    if ((store.failed && !save_commit()) || prepare_log(false) != READY) return false;
    memset(&pending, 0, sizeof(pending));
    store.editing = store.linking = true;
    return true;
}

// EEPROM pages are the unit of work. A diary clear changes one byte in a
// page. Sending that byte alone keeps the terminal turn short on slow flash.
static void mark_edit(size_t address, const uint8_t *source, size_t length) {
    while (length) {
        unsigned page = address / 128;
        unsigned start = address % 128;
        unsigned n = 128 - start;
        if (n > length) n = length;
        unsigned first = 0, last = n;
        while (first < last && eeprom[address + first] == source[first]) first++;
        while (last > first && eeprom[address + last - 1] == source[last - 1]) last--;
        if (first < last) {
            if (!pending.end[page] || pending.start[page] > start + first)
                pending.start[page] = start + first;
            if (pending.end[page] < start + last) pending.end[page] = start + last;
        }
        address += n;
        source += n;
        length -= n;
    }
}

static bool flush_edit(size_t length, bool last) {
    size_t at = store.base + store.tail;
    size_t payload = at + sizeof(Record) + pending.bytes;
    // A literal page plus its span is 132 bytes. Flushing that size
    // repeatedly spends a third program on four bytes. End each batch
    // on the SPI host's 64-byte grid, including across NOR page breaks.
    // A split span is contiguous on flash and stays private until seal.
    if (!last) length -= (payload + length) % 64;
    if (!length) return true;
    if (pending.bytes + length > RECORD_BYTES) return false;
    if (!pending.bytes) {
        const uint32_t magic = RECORD_MAGIC;
        if (!write_at(at, &magic, sizeof(magic))) return false;
    }
    if (!write_at(payload, block_check, length)) return false;
    pending.sum = crc(pending.sum, block_check, length);
    pending.bytes += length;
    pending.buffered -= length;
    memmove(block_check, block_check + length, pending.buffered);
    return true;
}

static bool stage_edit(bool finishing) {
    // The S3 memory SPI host issues at most 64 bytes per program command.
    // 384 bytes leave time for the peer's reply even at 5 ms per command.
    enum { BATCH = 384 };
    for (unsigned i = 0; i < sizeof(pending.end); i++) {
        if (!pending.end[i]) continue;
        unsigned start = i * 128 + pending.start[i];
        unsigned n = pending.end[i] - pending.start[i];
        pending.end[i] = 0;
        unsigned j = 0;
        while (j < n && !eeprom[start + j]) j++;
        Span span = {start, j == n ? n | ZERO_FILL : n};
        memcpy(block_check + pending.buffered, &span, sizeof(span));
        pending.buffered += sizeof(span);
        if (j != n) {
            memcpy(block_check + pending.buffered, eeprom + start, n);
            pending.buffered += n;
        }
        if (pending.buffered >= BATCH) {
            if (!flush_edit(BATCH, false)) return false;
            if (!finishing) return true;
        }
    }
    // Leave short runs buffered until useful work has accumulated.
    return (!finishing && pending.buffered < 128) || flush_edit(pending.buffered, finishing);
}

bool pw_host_exchange_step(void) {
    return store.linking && stage_edit(false);
}

static bool seal_edit(void) {
    if (!stage_edit(true)) return false;
    if (!pending.bytes) {
        if (!commit()) return false;
        store.linking = store.editing = false;
        return true;
    }
    size_t at = store.base + store.tail;
    record = (Record){.magic = RECORD_MAGIC, .bytes = pending.bytes, .runtime = store.runtime};
    uint32_t check = 0;
    record.crc = crc(0, &record, offsetof(Record, crc));
    for (size_t i = 0; i < record.bytes;) {
        size_t n = record.bytes - i;
        if (n > sizeof(block_check)) n = sizeof(block_check);
        if (!read_at(at + sizeof(Record) + i, block_check, n)) return false;
        check = crc(check, block_check, n);
        record.crc = crc(record.crc, block_check, n);
        i += n;
    }
    if (check != pending.sum) return false;
    size_t offset = offsetof(Record, runtime);
    if (!write_at(at + offset, &record.runtime, sizeof(record) - offset)) return false;
    // A timeout on the last program can still leave a complete record.
    // Confirm the entire header against the verified payload before
    // acknowledging. The bytes on flash decide which outcome to report.
    (void)write_at(at + offsetof(Record, bytes), &record.bytes, sizeof(record.bytes));
    Record written;
    if (!read_at(at, &written, sizeof(written)) || memcmp(&written, &record, sizeof(record)))
        return false;
    store.tail += sizeof(record) + record.bytes;
    remember_commit();
    store.linking = store.editing = false;
    return true;
}

bool pw_host_exchange_end(bool publish) {
    if (!store.linking) return false;
    if (publish && seal_edit()) return true;
    store.linking = false;
    if (!store.dirty) {
        store.editing = false;
        store.runtime = store.saved_runtime;
        return !publish;
    }
    if (!save_cancel_import()) {
        pw_host_fault("Could not recover the game after Connect");
        return false;
    }
    return !publish;
}

void pw_host_eeprom_read(uint16_t address, void *out, size_t length) {
    uint8_t *destination = out;
    while (length) {
        size_t count = EEPROM_SIZE - address;
        if (count > length) {
            count = length;
        }
        memcpy(destination, eeprom + address, count);
        destination += count;
        address = 0;
        length -= count;
    }
}

bool pw_host_eeprom_write(uint16_t address, const void *bytes, size_t length) {
    const uint8_t *source = bytes;
    bool changed = false;
    while (length) {
        size_t count = EEPROM_SIZE - address;
        if (count > length) {
            count = length;
        }
        if (memcmp(eeprom + address, source, count)) {
            // An update to an already copied page invalidates the
            // unpublished checkpoint. Later pages still come from RAM.
            if (address + count > EEPROM_SIZE - store.copied)
                store.spare = store.copied = 0;
            if (store.linking) mark_edit(address, source, count);
            memcpy(eeprom + address, source, count);
            memset(dirty_ranges + address / 128, 1, (address + count - 1) / 128 - address / 128 + 1);
            store.dirty = true;
            changed = true;
        }
        source += count;
        address = 0;
        length -= count;
    }
    return changed;
}

bool pw_host_runtime_load(PwRuntimeState *runtime) {
    if (!store.runtime.present) {
        return false;
    }
    *runtime = store.runtime;
    return true;
}

void pw_host_runtime_checkpoint(const PwRuntimeState *runtime) {
    store.runtime = *runtime;
    if (!store.editing && !store.dirty) {
        store.saved_runtime = *runtime;
        Retained next = {store.generation, store.published, *runtime, 0};
        next.crc = crc(0, &next, offsetof(Retained, crc));
        retained = next;
    }
}
