#include "../main/save.c"
#include "fake_idf.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static uint8_t flash[0x1f0000];
static uint8_t prepared[sizeof(flash)];
static uint8_t previous[65536];
static uint8_t expected[65536];
static uint8_t next_image[65536];
static esp_partition_t device;
static unsigned programs, erases, reads, cut_program;
static bool cut_half;
static bool fail_program;
static unsigned fail_after;
static unsigned fail_read;
static unsigned erase_commands, cut_erase;
static int reset_reason = ESP_RST_POWERON;
static jmp_buf cut;

const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label) {
    return &device;
}
int esp_reset_reason(void) {
    return reset_reason;
}
uint32_t esp_rom_crc32_le(uint32_t seed, const void *data, size_t n) {
    return (uint32_t)crc32(seed, data, (uInt)n);
}
int esp_partition_read(const esp_partition_t *part, size_t at, void *out, size_t n) {
    assert(at + n <= sizeof(flash));
    if (++reads == fail_read) return -1;
    memcpy(out, flash + at, n);
    return ESP_OK;
}
int esp_partition_erase_range(const esp_partition_t *part, size_t at, size_t n) {
    assert(at % 4096 == 0 && n % 4096 == 0 && at + n <= sizeof(flash));
    ++erases;
    while (n) {
        size_t count = n >= BLOCK && (at + 0x610000) % BLOCK == 0 ? BLOCK : SECTOR;
        ++erase_commands;
        size_t erased = erase_commands == cut_erase && cut_half ? count / 2 : count;
        memset(flash + at, 0xff, erased);
        if (erase_commands == cut_erase)
            longjmp(cut, 1);
        at += count;
        n -= count;
    }
    return ESP_OK;
}
int esp_partition_write(const esp_partition_t *part, size_t at, const void *bytes, size_t n) {
    const uint8_t *source = bytes;
    assert(at + n <= sizeof(flash));
    while (n) {
        size_t count = n < 64 ? n : 64;
        if (count > 256 - at % 256)
            count = 256 - at % 256;
        ++programs;
        size_t written = programs == cut_program && cut_half ? count / 2 : count;
        for (size_t i = 0; i < written; ++i) {
            assert((flash[at + i] & source[i]) == source[i]);
            flash[at + i] &= source[i];
        }
        if (programs == cut_program)
            longjmp(cut, 1);
        if (fail_program || programs == fail_after) {
            fail_program = false;
            return -1;
        }
        at += count;
        source += count;
        n -= count;
    }
    return ESP_OK;
}

void pw_host_fault(const char *message) {
    fprintf(stderr, "%s\n", message);
    abort();
}

static bool open_store_warm(int reason) {
    reset_reason = reason;
    return save_open();
}

static bool open_store(void) {
    memset(&retained, 0, sizeof(retained));
    return open_store_warm(ESP_RST_POWERON);
}

static void boot_store(void) {
    assert(open_store());
}

static void import_image(const uint8_t *image) {
    assert(save_begin_import(false));
    for (unsigned at = 0; at < 65536; at += 1024) {
        pw_host_eeprom_write(at, image + at, 1024);
    }
    assert(save_finish_import());
}

// Every failed read must leave the flash intact. A cold boot after the
// one-shot fault must recover the latest image without an intervening write.
static void check_read_failures(void) {
    memcpy(prepared, flash, sizeof(flash));
    reads = 0;
    boot_store();
    unsigned total = reads;
    memcpy(expected, eeprom, sizeof(expected));
    for (unsigned target = 1; target <= total; ++target) {
        reads = 0;
        fail_read = target;
        unsigned writes = programs + erases;
        assert(!open_store());
        assert(!save_commit());
        assert(!save_begin_import(false));
        assert(programs + erases == writes);
        assert(!memcmp(prepared, flash, sizeof(flash)));
        fail_read = 0;
        boot_store();
        assert(!memcmp(expected, eeprom, sizeof(expected)));
    }
    printf("Recovered the latest image after %u individual read failures\n", total);
}

void check_usb(const uint8_t *previous, const uint8_t *updated);

static void staged_walk(void) {
    assert(pw_host_exchange_begin());
    assert(!save_begin_import(false) && !save_commit() && !save_cancel_import());
    for (unsigned i = 0; i < 2048; i += 128) {
        pw_host_eeprom_write(0xd700 + i, expected + 0xd700 + i, 128);
        pw_host_eeprom_write(0x8f00 + i, expected + 0x8f00 + i, 128);
        assert(pw_host_exchange_step());
    }
    // A repeated write can replace staged data before publication.
    pw_host_eeprom_write(0xd700, (uint8_t[128]){0}, 128);
    pw_host_eeprom_write(0xd700, expected + 0xd700, 128);
    pw_host_eeprom_write(0x80, expected + 0x80, 384);
    pw_host_runtime_checkpoint(&(PwRuntimeState){.present = 1, .daily_steps = 56789});
    assert(pw_host_exchange_end(true));
}

static void check_staging(void) {
    memcpy(previous, eeprom, sizeof(previous));
    memcpy(prepared, flash, sizeof(flash));
    memcpy(expected, eeprom, sizeof(expected));
    memset(expected + 0x80, 0, 384);
    memset(expected + 0xd700, 47, 2048);
    memset(expected + 0x8f00, 123, 2048);
    programs = 0;
    staged_walk();
    unsigned total = programs;
    // Magic, runtime (one or two operations), length and at most one
    // extra command to reach the first aligned boundary.
    assert(total <= (record.bytes + 63) / 64 + 5 &&
           "Hold the last partial 64 bytes until the next turn or publication");
    boot_store();
    assert(!memcmp(expected, eeprom, sizeof(eeprom)) && store.runtime.daily_steps == 56789);
    assert(pw_host_exchange_begin() && pw_host_exchange_end(true)); // Empty collection.
    for (unsigned half = 0; half < 2; half++) {
        for (unsigned target = 1; target <= total; target++) {
            memcpy(flash, prepared, sizeof(flash));
            boot_store();
            programs = 0;
            cut_program = target;
            cut_half = half;
            if (!setjmp(cut)) {
                staged_walk();
                assert(!"Cut every provisional and terminal program");
            }
            cut_program = 0;
            boot_store();
            bool published = store.runtime.daily_steps == 56789;
            assert(published == (!half && target == total));
            assert(!memcmp(published ? expected : previous, eeprom, sizeof(eeprom)) &&
                   "Tie runtime, status, staged bytes and activated course to one publication");
        }
    }
    memcpy(flash, prepared, sizeof(flash));
    boot_store();
    for (unsigned error = 0; error < 3; error++) {
        assert(pw_host_exchange_begin());
        pw_host_eeprom_write(0x80, expected + 0x80, 384);
        pw_host_eeprom_write(0xd700, expected + 0xd700, 2048);
        fail_program = error == 1;
        assert(pw_host_exchange_step() == (error != 1));
        if (error == 2) {
            flash[store.base + store.tail + sizeof(Record) + 7] ^= 1;
            assert(!pw_host_exchange_end(true));
        } else {
            assert(pw_host_exchange_end(false));
        }
        assert(!memcmp(previous, eeprom, sizeof(eeprom)) && !store.dirty);
        boot_store();
        assert(!memcmp(previous, eeprom, sizeof(eeprom)));
    }
    memcpy(flash, prepared, sizeof(flash));
    boot_store();
    programs = 0;
    fail_after = total; // The NOR finished but the driver reported a failure.
    staged_walk();
    fail_after = 0;
    assert(programs == total && !memcmp(expected, eeprom, sizeof(eeprom)));
    boot_store();
    assert(!memcmp(expected, eeprom, sizeof(eeprom)) &&
           "Use the durable header if the last program reported late");
    printf("Connect kept saves atomic across %u power cuts, cancellation and write faults\n", total * 2);
}

// A quick retry can interrupt idle maintenance at any sector or page.
// Start with a torn log and an occupied spare, as after a second abort.
static void check_rotation(void) {
    memset(flash, 0xff, sizeof(flash));
    memset(flash, 7, EEPROM_SIZE);
    memcpy(flash, "nintendo", 8);
    memset(flash + BANK0 + BANK_SIZE, 0, 3 * BLOCK);
    boot_store();
    assert(!save_maintain() && store.generation == 1);
    memcpy(previous, eeprom, sizeof(previous));
    assert(pw_host_exchange_begin());
    pw_host_eeprom_write(0xd700, (uint8_t[512]){1}, 512);
    assert(pw_host_exchange_step() && pw_host_exchange_end(false));
    assert(store.tail == BANK_SIZE);
    memcpy(prepared, flash, sizeof(prepared));
    unsigned slices = 0;
    bool more;
    do {
        unsigned low = programs, commands = erase_commands;
        more = save_maintain();
        assert(++slices < 512 && !store.failed);
        assert(programs - low <= 4 && erase_commands - commands <= 1 &&
               (programs == low || erase_commands == commands) &&
               "Yield to controls and USB after one page or one sector");
        uint8_t cursor[sizeof(store)];
        memcpy(cursor, &store, sizeof(cursor));
        boot_store();
        assert(!memcmp(previous, eeprom, sizeof(previous)) && "Keep the active bank until seal");
        memcpy(&store, cursor, sizeof(store));
    } while (more);
    assert(store.generation == 2);
    unsigned ops = reads + programs + erases;
    assert(pw_host_exchange_begin() && ops == reads + programs + erases);
    assert(pw_host_exchange_end(false));

    // Change a page either side of the copy frontier, then publish from
    // the new RAM image. A retry in the middle must finish the same copy.
    for (int change = -1; change < 2; ++change) {
        memcpy(flash, prepared, sizeof(flash));
        boot_store();
        while (store.copied < 4096) assert(save_maintain());
        memcpy(expected, previous, sizeof(expected));
        if (change < 0) {
            unsigned old = programs;
            assert(pw_host_exchange_begin());
            assert(programs - old < 1000 && "Resume the checkpoint before a quick retry");
            assert(pw_host_exchange_end(false));
        } else {
            size_t at = change ? 64000 : 0x156;
            expected[at] ^= 12;
            pw_host_eeprom_write(at, expected + at, 1);
            unsigned old = programs;
            assert(save_commit());
            if (!change) assert(programs - old < 1000 && "Copy the frequent counters last");
        }
        boot_store();
        assert(store.generation == 2 && !memcmp(expected, eeprom, sizeof(eeprom)));
    }
    printf("Rebooted at %u idle boundaries, resumed Connect and saved new progress during rotation\n", slices);
}

static void check_preparation(void) {
    // Raw migration and erasing the next occupied log block can outlast
    // discovery. Once ready, all repeated idle checks must be pure RAM.
    memset(flash, 0xff, sizeof(flash));
    memset(flash, 7, EEPROM_SIZE);
    memcpy(flash, "nintendo", 8);
    memset(flash + BANK0 + 2 * BLOCK, 0, BLOCK);
    boot_store();
    unsigned old_erases = erases;
    save_maintain();
    assert(store.generation && erases > old_erases && "Reserve the next block before Connect");
    unsigned idle = programs + erases + reads;
    for (int i = 0; i < 5; ++i) save_maintain();
    assert(programs + erases + reads == idle && "Avoid flash traffic in the idle loop");
    uint8_t page[24] = {8};
    pw_host_eeprom_write(0x156, page, sizeof(page));
    pw_host_eeprom_write(0x256, page, sizeof(page));
    assert(save_commit());
    unsigned prepared = programs + erases + reads;
    assert(pw_host_exchange_begin());
    assert(programs + erases + reads == prepared &&
           "Include the ordinary progress checkpoint in the pre-discovery reserve");
    assert(pw_host_exchange_end(false));
    memset(flash, 0xff, sizeof(flash));
    memset(&retained, 0, sizeof(retained));
    erases=erase_commands=programs=reads=0;
}

int main(void) {
    check_rotation();
    check_preparation();
    memset(flash, 0xff, sizeof(flash));
    for (unsigned i = 0; i < 65536; ++i)
        flash[i] = (uint8_t)(i * 13 + i / 128);
    memcpy(flash, "nintendo", 8);
    boot_store();
    assert(save_commit()); // Prepare a published bank and erased space.
    assert(!memcmp(flash, "\0\0\0\0", 4));
    memcpy(prepared, flash, sizeof(flash));
    memcpy(previous, eeprom, sizeof(eeprom));
    memcpy(expected, previous, sizeof(expected));
    memset(expected + 512, 0xab, 4096);
    memset(expected + 65000, 0x37, 536);
    check_usb(previous, expected);
    boot_store();
    assert(!memcmp(eeprom, expected, sizeof(eeprom)));
    memcpy(flash, prepared, sizeof(flash));
    boot_store();
    programs = 0;
    import_image(expected);
    unsigned total = programs;
    boot_store();
    assert(memcmp(eeprom, expected, sizeof(eeprom)) == 0);

    for (unsigned half = 0; half < 2; ++half) {
        for (unsigned target = 1; target <= total; ++target) {
            memcpy(flash, prepared, sizeof(flash));
            cut_program = 0;
            boot_store();
            programs = 0;
            cut_program = target;
            cut_half = half;
            if (setjmp(cut) == 0) {
                import_image(expected);
                assert(!"Expected power cut");
            }
            cut_program = 0;
            boot_store();
            assert(!memcmp(eeprom, previous, sizeof(eeprom)) ||
                   !memcmp(eeprom, expected, sizeof(eeprom)));
            if (store.generation) {
                assert(!memcmp(flash, "\0\0\0\0", 4));
            }
            const uint8_t *wanted = !memcmp(eeprom, expected, sizeof(eeprom)) ? expected : previous;
            memcpy(next_image, wanted, sizeof(next_image));
            next_image[43] ^= 0x5a;
            pw_host_eeprom_write(43, next_image + 43, 1);
            assert(save_commit());
            boot_store();
            assert(memcmp(eeprom, next_image, sizeof(eeprom)) == 0);
        }
    }
    printf("%u hardware-program cut points, both halfway and after programming: old or fully "
           "committed 64 KiB image recovered, then a new save and reboot succeeded\n",
           total);

    memcpy(flash, prepared, sizeof(flash));
    boot_store();
    assert(save_begin_import(false));
    pw_host_eeprom_write(100, "partial", 7);
    unsigned generation = store.generation;
    boot_store();
    uint8_t changed = previous[42] ^ 0x55;
    pw_host_eeprom_write(42, &changed, 1);
    assert(save_commit());
    assert(store.generation == generation);
    boot_store();
    previous[42] = changed;
    assert(memcmp(eeprom, previous, sizeof(eeprom)) == 0);
    printf("RAM-only unfinished upload left its bank unchanged; next commit survived reboot\n");

    memcpy(flash, prepared, sizeof(flash));
    boot_store();
    memcpy(previous, eeprom, sizeof(eeprom));
    assert(save_begin_import(false));
    pw_host_eeprom_write(100, "partial", 7);
    unsigned before_programs = programs;
    unsigned before_erases = erases;
    assert(save_cancel_import());
    assert(programs == before_programs && erases == before_erases);
    assert(memcmp(eeprom, previous, sizeof(eeprom)) == 0);
    assert(save_begin_import(false));
    assert(!save_begin_import(false));
    assert(!save_commit());
    assert(save_cancel_import());
    printf("Live abort restored the previous image without flash writes\n");
    memset(flash, 0xff, sizeof(flash));
    memcpy(flash, previous, sizeof(previous));
    memcpy(prepared, flash, sizeof(flash));
    boot_store();
    changed = previous[43] ^ 0x33;
    pw_host_eeprom_write(43, &changed, 1);
    programs = 0;
    assert(save_commit());
    memcpy(expected, eeprom, sizeof(expected));
    total = programs;
    // Interrupt any subset of the final publication marker's programmed bits.
    // The raw import remains usable until all four marker bytes are complete.
    uint32_t pending = ~BANK_MAGIC;
    unsigned marker_cuts = 0;
    for (uint32_t remaining = pending; remaining; remaining = (remaining - 1) & pending) {
        uint32_t torn = BANK_MAGIC | remaining;
        memcpy(flash, previous, sizeof(previous));
        memcpy(flash + BANK0 + offsetof(BankHeader, magic), &torn, sizeof(torn));
        boot_store();
        assert(!store.generation && !memcmp(eeprom, previous, sizeof(previous)));
        ++marker_cuts;
    }
    printf("%u partial publication markers recovered the intact raw import\n", marker_cuts);
    for (unsigned half = 0; half < 2; ++half) {
        for (unsigned target = 1; target <= total; ++target) {
            memcpy(flash, prepared, sizeof(flash));
            cut_program = 0;
            boot_store();
            pw_host_eeprom_write(43, &changed, 1);
            programs = 0;
            cut_program = target;
            cut_half = half;
            if (setjmp(cut) == 0) {
                save_commit();
                assert(!"Expected snapshot power cut");
            }
            cut_program = 0;
            boot_store();
            assert(!memcmp(eeprom, previous, sizeof(eeprom)) ||
                   !memcmp(eeprom, expected, sizeof(eeprom)));
            if (store.generation) {
                assert(!memcmp(flash, "\0\0\0\0", 4));
            }
        }
    }
    printf("%u first-bank program cut points, both halfway and after programming: old or complete "
           "new image recovered\n",
           total);
    // Create two generations through ordinary imports and reuse the older
    // bank. Both erases and programs can be interrupted during publication.
    memset(flash, 0xff, sizeof(flash));
    memcpy(flash, previous, sizeof(previous));
    boot_store();
    assert(save_commit());
    for (unsigned i = 1; store.generation < 2; ++i) {
        assert(i < 32);
        memset(previous + 8, i, sizeof(previous) - 8);
        import_image(previous);
    }
    check_read_failures();
    uint8_t update = 0x99;
    pw_host_eeprom_write(42, &update, 1);
    assert(save_commit());
    previous[42] = update;
    check_read_failures();
    // With multiple valid banks a read fault must also block recovery import.
    fail_read = reads + 3;
    assert(!save_begin_import(true));
    fail_read = 0;
    assert(!save_commit());
    boot_store();
    assert(!memcmp(eeprom, previous, sizeof(previous)));

    memcpy(prepared, flash, sizeof(flash));
    memcpy(expected, previous, sizeof(expected));
    memset(expected + 8, 0x57, sizeof(expected) - 8);
    programs = erase_commands = 0;
    assert(save_begin_import(true));
    pw_host_eeprom_write(0, expected, sizeof(expected));
    assert(save_finish_import());
    unsigned write_count = programs, erase_count = erase_commands;
    assert(write_count && erase_count);
    for (unsigned erase_cut = 0; erase_cut < 2; ++erase_cut) {
        unsigned count = erase_cut ? erase_count : write_count;
        for (unsigned half = 0; half < 2; ++half) {
            for (unsigned target = 1; target <= count; ++target) {
                memcpy(flash, prepared, sizeof(flash));
                boot_store();
                programs = erase_commands = 0;
                cut_half = half;
                cut_program = erase_cut ? 0 : target;
                cut_erase = erase_cut ? target : 0;
                if (setjmp(cut) == 0) {
                    assert(save_begin_import(true));
                    pw_host_eeprom_write(0, expected, sizeof(expected));
                    save_finish_import();
                    assert(!"Expected recovery import cut");
                }
                cut_program = cut_erase = 0;
                boot_store();
                assert(!memcmp(eeprom, previous, sizeof(previous)) ||
                       !memcmp(eeprom, expected, sizeof(expected)));
            }
        }
    }
    printf("Recovery import survived cuts during %u programs and %u erases\n",
           write_count, erase_count);
    // Arbitrary imported bytes can produce a full-image delta. Replay and the
    // exporter must agree even when the encoded record exceeds 65535 bytes.
    boot_store();
    memcpy(expected, eeprom, sizeof(expected));
    for (unsigned i = 8; i < sizeof(expected); ++i) expected[i] ^= 0x5a;
    assert(pw_host_eeprom_write(0, expected, sizeof(expected)));
    assert(save_commit());
    boot_store();
    assert(!memcmp(eeprom, expected, sizeof(eeprom)));
    FILE *out = fopen("storage-flash.bin", "wb");
    assert(out && fwrite(flash, 1, sizeof(flash), out) == sizeof(flash));
    fclose(out);
    out = fopen("storage-expected.bin", "wb");
    assert(out && fwrite(eeprom, 1, sizeof(eeprom), out) == sizeof(eeprom));
    fclose(out);
    printf("Full-image delta recovered all 65536 bytes\n");

    // An unsupported store must never resurrect its original raw import.
    for (size_t base = BANK0; base <= BANK0 + BANK_SIZE; base += BANK_SIZE) {
        for (size_t shift = 0; shift <= SECTOR; shift += SECTOR) {
            memset(flash, 0xff, sizeof(flash));
            memcpy(flash, previous, sizeof(previous));
            memcpy(flash + base + shift + offsetof(BankHeader, magic), "SWK3", 4);
            unsigned before_writes = programs + erases;
            assert(!open_store());
            assert(programs + erases == before_writes);
        }
    }
    // Abandoning an import must not resume a game over unreadable bytes.
    memcpy(flash, prepared, sizeof(flash));
    boot_store();
    assert(save_begin_import(false));
    pw_host_eeprom_write(100, "partial", 7);
    fail_read = reads + 1;
    assert(!save_cancel_import());
    assert(!save_commit());
    fail_read = 0;
    boot_store();
    assert(!memcmp(previous, eeprom, sizeof(previous)));
    // A runtime NOR error keeps the live image, then retries into the other bank.
    memset(flash, 0xff, sizeof(flash));
    memcpy(flash, previous, sizeof(previous));
    boot_store();
    assert(save_commit());
    memcpy(next_image, eeprom, sizeof(eeprom));
    next_image[91] ^= 0x35;
    pw_host_eeprom_write(91, next_image + 91, 1);
    fail_program = true;
    assert(!save_commit());
    assert(!memcmp(eeprom, next_image, sizeof(eeprom)));
    assert(save_commit());
    boot_store();
    assert(!memcmp(eeprom, next_image, sizeof(eeprom)));
    printf("Runtime program failure preserved RAM; retry and reboot recovered the new save\n");
    // A consumed import remains ineligible even when both bank headers are lost.
    memset(flash, 0xff, sizeof(flash));
    memcpy(flash, previous, sizeof(previous));
    memset(flash, 0, 4);
    assert(!open_store());
    // The same protection applies to a walker initialized without an import.
    memset(flash, 0xff, sizeof(flash));
    boot_store();
    assert(save_commit());
    assert(!memcmp(flash, "\0\0\0\0", 4));
    unsigned before_writes = programs + erases;
    boot_store();
    assert(programs + erases == before_writes);
    memset(flash + BANK0, 0xff, sizeof(BankHeader));
    assert(!open_store());
    printf("Consumed imports and unsupported banks never fall back to a stale or blank walker\n");

    // Warm-reset (WDT/SW/brownout) RTC_NOINIT_ATTR retained checkpoint fuzzing:
    // valid retained survives warm reset; any single-byte corruption, stale
    // generation/position, or cold ESP_RST_POWERON safely falls back to NOR flash.
    memset(flash, 0xff, sizeof(flash));
    memcpy(flash, previous, sizeof(previous));
    boot_store();
    PwRuntimeState baseline = {
        .calendar_us = 1000000ULL, .daily_steps = 123, .hour_steps = 45,
        .social_elapsed_seconds = 60, .random_state = 0x11223344u,
        .rollover_hour_bcd = 0x00, .present = 1,
    };
    pw_host_runtime_checkpoint(&baseline);
    assert(save_commit());
    PwRuntimeState fresher = baseline;
    fresher.calendar_us = 2500000ULL;
    fresher.daily_steps = 789;
    fresher.random_state = 0x55667788u;
    pw_host_runtime_checkpoint(&fresher);
    Retained snapshot_retained = retained;

    assert(open_store_warm(ESP_RST_POWERON + 1));
    PwRuntimeState loaded = {0};
    assert(pw_host_runtime_load(&loaded) && loaded.daily_steps == 789 &&
           loaded.random_state == 0x55667788u);

    // Every single byte flip across Retained's payload and CRC must be rejected cleanly on warm reset.
    const size_t retained_checked_bytes = offsetof(Retained, crc) + sizeof(retained.crc);
    for (size_t i = 0; i < retained_checked_bytes; ++i) {
        retained = snapshot_retained;
        ((uint8_t *)&retained)[i] ^= 0x80u;
        assert(open_store_warm(ESP_RST_POWERON + 2));
        memset(&loaded, 0, sizeof(loaded));
        assert(pw_host_runtime_load(&loaded) && loaded.daily_steps == 123 &&
               loaded.random_state == 0x11223344u);
    }
    // Cold power-on ignores retained even when valid.
    retained = snapshot_retained;
    reset_reason = ESP_RST_POWERON;
    memset(&store, 0, sizeof(store));
    memset(eeprom, 0, sizeof(eeprom));
    memset(dirty_ranges, 0, sizeof(dirty_ranges));
    partition = NULL;
    assert(save_open());
    memset(&loaded, 0, sizeof(loaded));
    assert(pw_host_runtime_load(&loaded) && loaded.daily_steps == 123);
    printf("Warm-reset RTC_NOINIT_ATTR recovery verified across %zu byte-corruption cases\n",
           sizeof(Retained));
    check_staging();
    return 0;
}
