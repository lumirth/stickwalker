/* A retail Pokéwalker for the end-to-end journeys, built from the unmodified
 * upstream sources: the infrared protocol (support/ir.c), the M95512 EEPROM
 * driver, the support library, the friend records and the globals. This file
 * supplies what the H8/38606 around that code would: its serial port (SCI3 in
 * IrDA mode), Timer W, the SSU with the M95512 on it, its clock, and the few
 * application calls the protocol makes on the way out.
 *
 * The EEPROM's SPI clock: the main loop leaves lowPowerClock clear when a view
 * starts infrared, so EepromConfigure writes SSMR 0x87, which hardware.h reads
 * as the subclock / 2. At 16 kHz a walker would take ~250 ms to read its status
 * after a peer's ACK, past the 97.7 ms the peer waits, so no two walkers could
 * connect, and ~0.75 s to draw a screen. Both settings are taken as phi / 4,
 * 921.6 kHz, which hardware.h gives 0x86.
 *
 * Time. The walker runs on its own thread and gives control back whenever its
 * clock reaches the horizon the host asked for, so the host can interleave it
 * with the Stick a few microseconds at a time. Its clock advances by CPU work
 * and nothing else: the upstream objects are built with basic-block coverage
 * callbacks, and every block executed costs STATES_PER_BLOCK states of the
 * walker's 3.6864 MHz clock. That is an estimate of the H8/300H's average
 * block (three to four instructions of two to four states), not a measurement;
 * the host can scale it. A register access costs four states more.
 *
 * Data model. The H8 compiler's int is 16 bits and nothing aligns past two
 * bytes; prelude.h gives the walker's sources both. Byte order stays the
 * host's: every multi-byte value the protocol puts on the wire is either
 * copied from a byte image (EEPROM or a received packet), which keeps its
 * bytes, or one of the native counts below, which the host stores
 * byte-swapped so the walker's struct stores write them big-endian, as the H8
 * does. A difference of two Timer W counts is unsigned on the H8; here TCNT
 * reads as an unsigned int, so differences stay unsigned, but one that spans
 * the counter's wrap (every two seconds) comes out large instead of small:
 * a busy wait that spans the wrap ends early. */
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "types.h"
#include "project.h"
#include "support/ir.h"
#include "support/lib_common.h"
#include "application/pw_eeprom_m95512.h"

/* Stick CPU cycles per second: the host's clock. */
#define HOST_HZ 240000000.0
/* The walker's main clock (SCI3 at 115,200 baud is phi/32) and subclock. */
#define PHI_HZ 3686400.0
#define SUB_HZ 32768.0
#define STATES_PER_BLOCK 10.0
#define ACCESS_STATES 4.0
/* M95512 page program, typical and datasheet maximum (tW). */
#define EEPROM_WRITE_TYPICAL_S 0.0011
#define EEPROM_WRITE_MAXIMUM_S 0.005

/* ---- Clock and the hand-off between the host and the walker thread. ---- */

static double now;          /* walker time, host cycles */
static double state_cycles; /* host cycles per walker state */
static double sub_cycles;   /* host cycles per Timer W count */
static double block_states = STATES_PER_BLOCK;
static double horizon;
static bool walker_turn;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turned = PTHREAD_COND_INITIALIZER;
static pthread_t thread;
static bool started;
static bool coverage_on;

static void hand_back(void)
{
    pthread_mutex_lock(&lock);
    walker_turn = false;
    pthread_cond_broadcast(&turned);
    while (!walker_turn) {
        pthread_cond_wait(&turned, &lock);
    }
    pthread_mutex_unlock(&lock);
}

static void bring_up_to_date(void);

/* The walker spends `states`; past the horizon it brings its peripherals up
 * to date, so the host sees every byte begun by then, and waits. */
static void spend(double states)
{
    now += states * state_cycles;
    while (now >= horizon) {
        bring_up_to_date();
        hand_back();
    }
}

void __sanitizer_cov_trace_pc_guard_init(uint32_t *start, uint32_t *stop)
{
    for (uint32_t *guard = start; guard < stop; guard++) {
        *guard = 1;
    }
}

void __sanitizer_cov_trace_pc_guard(uint32_t *guard)
{
    (void)guard;
    if (coverage_on) {
        spend(block_states);
    }
}

/* ---- SCI3: a UART in IrDA mode with one received byte held in RDR3. ---- */

#define RX_CAPACITY 1024
#define TX_CAPACITY 4096

static struct uw_sci3 sci3;
static struct uw_sci3 sci3_seen;
static struct { uint64_t at; uint8_t byte; } rx[RX_CAPACITY];
static size_t rx_head, rx_tail;
static uint8_t rdr;
static bool rdrf, oer;
static uint32_t overruns;
static double bit_cycles;
static bool tdr_full;
static uint8_t tdr;
static double tdr_written;
static double shifter_free;
static struct { uint64_t at; uint8_t byte; } tx[TX_CAPACITY];
static size_t tx_count;

static struct uw_io io, io_seen;
static struct uw_tw tw;
static struct uw_ssu ssu, ssu_seen;
static struct uw_wdt wdt;
static union uw_ckstpr1 ckstpr1;
static union uw_ckstpr2 ckstpr2;
static union uw_irr1 irr1;
static union uw_syscr syscr1, syscr2;

static bool transceiver_on(void) { return (io.PDR3.BYTE & 1u) == 0; }
static bool sci3_tx(void) { return (sci3.SCR3.BYTE & 0x20u) != 0; }
static bool sci3_rx(void) { return (sci3.SCR3.BYTE & 0x10u) != 0; }

static void sci3_update(void)
{
    /* A write to TDR3 since the last look. */
    if (sci3.TDR3 != 0x100u) {
        if (sci3_tx() && !tdr_full) {
            tdr = (uint8_t)sci3.TDR3;
            tdr_full = true;
            tdr_written = now;
        }
        sci3.TDR3 = 0x100u;
    }
    /* Software clears an error flag by writing 0 over a 1 it read. */
    if (sci3_seen.SSR3.BIT.OER && !sci3.SSR3.BIT.OER) {
        oer = false;
    }
    if (tdr_full) {
        double load = tdr_written > shifter_free ? tdr_written : shifter_free;
        if (load <= now) {
            if (transceiver_on() && tx_count < TX_CAPACITY) {
                tx[tx_count].at = (uint64_t)load;
                tx[tx_count].byte = tdr;
                tx_count++;
            }
            shifter_free = load + 10.0 * bit_cycles;
            tdr_full = false;
        }
    }
    while (rx_head != rx_tail && rx[rx_head].at <= (uint64_t)now) {
        if (!transceiver_on() || !sci3_rx() || oer) {
            /* Dropped: receiver off, or halted by an overrun. */
        } else if (rdrf) {
            oer = true;
            overruns++;
        } else {
            rdr = rx[rx_head].byte;
            rdrf = true;
        }
        rx_head = (rx_head + 1) % RX_CAPACITY;
    }
    sci3.SSR3.BIT.TDRE = !tdr_full;
    sci3.SSR3.BIT.TEND = !tdr_full && shifter_free <= now;
    sci3.SSR3.BIT.RDRF = rdrf;
    sci3.SSR3.BIT.OER = oer;
    sci3_seen = sci3;
}

static unsigned char rdr3_read(void)
{
    rdrf = false;
    sci3.SSR3.BIT.RDRF = 0;
    sci3_seen.SSR3.BIT.RDRF = 0;
    return rdr;
}

/* ---- The M95512 on the SSU, chip select on P12. ---- */

static uint8_t eeprom[65536];
static uint8_t page[128];
static enum { EE_IDLE, EE_OPCODE, EE_ADDR_HI, EE_ADDR_LO, EE_DATA, EE_STATUS, EE_IGNORE } ee_state;
static uint8_t ee_opcode;
static uint16_t ee_address;
static uint16_t ee_page_base;
static bool ee_page_dirty[128];
static bool ee_wel;
static double ee_busy_until;
static double ee_write_cycles;
static bool ee_selected;
static bool ssu_tdr_full;
static uint8_t ssu_tdr;
static double ssu_tdr_written;
static double ssu_free;
static uint8_t ssu_rdr;
static bool ssu_rdrf, ssu_orer;

static bool ee_busy(void) { return now < ee_busy_until; }

static uint8_t ee_exchange(uint8_t mosi)
{
    if (!ee_selected) {
        return 0xff;
    }
    switch (ee_state) {
    case EE_OPCODE:
        ee_opcode = mosi;
        if (mosi == EEPROM_CMD_READ_STATUS) {
            ee_state = EE_STATUS;
        } else if (ee_busy()) {
            ee_state = EE_IGNORE;
        } else if (mosi == EEPROM_CMD_WRITE_ENABLE) {
            ee_wel = true;
            ee_state = EE_IGNORE;
        } else if (mosi == EEPROM_CMD_READ || mosi == EEPROM_CMD_PAGE_PROGRAM) {
            ee_state = EE_ADDR_HI;
        } else {
            ee_state = EE_IGNORE;
        }
        return 0xff;
    case EE_ADDR_HI:
        ee_address = (uint16_t)(mosi << 8);
        ee_state = EE_ADDR_LO;
        return 0xff;
    case EE_ADDR_LO:
        ee_address |= mosi;
        ee_page_base = ee_address & 0xff80u;
        memset(ee_page_dirty, 0, sizeof ee_page_dirty);
        ee_state = EE_DATA;
        return 0xff;
    case EE_DATA:
        if (ee_opcode == EEPROM_CMD_READ) {
            uint8_t out = eeprom[ee_address];
            ee_address++;
            return out;
        }
        if (ee_wel) {
            unsigned offset = ee_address & 0x7fu;
            page[offset] = mosi;
            ee_page_dirty[offset] = true;
            ee_address = (uint16_t)(ee_page_base | ((offset + 1u) & 0x7fu));
        }
        return 0xff;
    case EE_STATUS:
        return (uint8_t)((ee_busy() ? 1u : 0u) | (ee_wel ? 2u : 0u));
    default:
        return 0xff;
    }
}

static void ee_select(bool selected)
{
    if (selected == ee_selected) {
        return;
    }
    ee_selected = selected;
    if (selected) {
        ee_state = EE_OPCODE;
        return;
    }
    if (ee_state == EE_DATA && ee_opcode == EEPROM_CMD_PAGE_PROGRAM && ee_wel) {
        bool any = false;
        for (unsigned i = 0; i < 128u; i++) {
            if (ee_page_dirty[i]) {
                eeprom[ee_page_base | i] = page[i];
                any = true;
            }
        }
        if (any) {
            ee_busy_until = now + ee_write_cycles;
        }
        ee_wel = false;
    }
    ee_state = EE_IDLE;
}

static double ssu_byte_cycles(void)
{
    /* Eight clocks a byte at phi / 4 (see the top of this file). */
    return 8.0 * 4.0 * state_cycles;
}

static void ssu_update(void)
{
    bool te = ssu.SSER.BIT.TE, re = ssu.SSER.BIT.RE;
    if (ssu.SSTDR != 0x100u) {
        if (te && !ssu_tdr_full) {
            ssu_tdr = (uint8_t)ssu.SSTDR;
            ssu_tdr_full = true;
            ssu_tdr_written = now;
        }
        ssu.SSTDR = 0x100u;
    }
    if (ssu_seen.SSSR.BIT.ORER && !ssu.SSSR.BIT.ORER) {
        ssu_orer = false;
    }
    if (ssu_seen.SSSR.BIT.RDRF && !ssu.SSSR.BIT.RDRF) {
        ssu_rdrf = false;
    }
    if (ssu_tdr_full) {
        double start = ssu_tdr_written > ssu_free ? ssu_tdr_written : ssu_free;
        double done = start + ssu_byte_cycles();
        if (done <= now) {
            uint8_t miso = ee_exchange(ssu_tdr);
            if (re) {
                if (ssu_rdrf) {
                    ssu_orer = true;
                } else {
                    ssu_rdr = miso;
                    ssu_rdrf = true;
                }
            }
            ssu_free = done;
            ssu_tdr_full = false;
        }
    }
    ssu.SSSR.BIT.TDRE = !ssu_tdr_full;
    ssu.SSSR.BIT.TEND = !ssu_tdr_full && ssu_free <= now;
    ssu.SSSR.BIT.RDRF = ssu_rdrf;
    ssu.SSSR.BIT.ORER = ssu_orer;
    ssu_seen = ssu;
}

static unsigned char ssrdr_read(void)
{
    ssu_rdrf = false;
    ssu.SSSR.BIT.RDRF = 0;
    ssu_seen.SSSR.BIT.RDRF = 0;
    return ssu_rdr;
}

/* ---- Register access: every one brings the models up to date. ---- */

static void bring_up_to_date(void)
{
    if (io_seen.PDR1.BIT.B2 != io.PDR1.BIT.B2) {
        /* Finish the byte in flight before the chip select moves. */
        ssu_update();
        ee_select(io.PDR1.BIT.B2 == 0);
    }
    io_seen = io;
    sci3_update();
    ssu_update();
    tw.TCNT = (unsigned int)((uint64_t)(now / sub_cycles) & 0xffffu);
}

static void update(void)
{
    /* The access itself: an absolute-address byte move, four states. */
    spend(ACCESS_STATES);
    bring_up_to_date();
}

volatile struct uw_sci3 *uw_sci3(void) { update(); return &sci3; }
volatile struct uw_tw *uw_tw(void) { update(); return &tw; }
volatile struct uw_io *uw_io(void) { update(); return &io; }
volatile struct uw_ssu *uw_ssu(void) { update(); return &ssu; }
volatile struct uw_wdt *uw_wdt(void) { update(); return &wdt; }
volatile union uw_ckstpr1 *uw_ckstpr1(void) { update(); return &ckstpr1; }
volatile union uw_ckstpr2 *uw_ckstpr2(void) { update(); return &ckstpr2; }
volatile union uw_irr1 *uw_irr1(void) { update(); return &irr1; }
volatile union uw_syscr *uw_syscr1(void) { update(); return &syscr1; }
volatile union uw_syscr *uw_syscr2(void) { update(); return &syscr2; }

void uw_sleep(void) {}

/* ---- The application around the protocol. ---- */

static volatile bool finished;
static uint8_t completion;

/* The session is over: the walker would now run its result screens. */
void IrComplete(void)
{
    completion = g_work.irc.work.completionAction;
    finished = true;
}

/* As h8_resetprg.c keeps the peer's status; the clock it would set stays. */
void StatusApplyTime(void)
{
    g_work.irc.statusA.status = *(DeviceStatus *)IrPayload();
}

/* Screens and sounds the friend code reaches outside an infrared session. */
void BeepLoadScore(void) {}
void DiaryAppend(void) {}
void DisplayBlit(void) {}
void DisplayBottomNameFrame(void) {}
void DisplayFillRect(void) {}
void DisplayNameFrame(void) {}
void DisplaySelectBank(void) {}
void DisplayWriteSpan(void) {}
void HomeInit(void) {}
void SetView(void) {}
void StoreTotalSteps(void) {}

/* ---- The walker thread: a press of the connect screen, then the loop. ---- */

static double begin_at;

static void *walker_main(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&lock);
    while (!walker_turn) {
        pthread_cond_wait(&turned, &lock);
    }
    pthread_mutex_unlock(&lock);
    while (now < begin_at) {
        now = begin_at < horizon ? begin_at : horizon;
        if (now < begin_at) {
            hand_back();
        }
    }
    coverage_on = true;
    IrBegin();
    while (!finished) {
        IrProtocolTick();
    }
    coverage_on = false;
    for (;;) {
        now = horizon;
        hand_back();
    }
    return NULL;
}

static uint32_t bswap32(uint32_t v)
{
    return (v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) | (v << 24);
}

/* ---- The host's side. ---- */

/* Open the walker on `image` (a 64 KiB EEPROM). `ppm` offsets both of its
 * crystals; it presses connect at host cycle `begin`. */
int upstream_walker_open(const uint8_t *image, double ppm, uint32_t random_state,
                         uint32_t daily_steps, uint32_t hour_steps, uint64_t begin,
                         int slow_eeprom, double states_per_block)
{
    if (started) {
        return -1;
    }
    memcpy(eeprom, image, sizeof eeprom);
    double scale = 1.0 + ppm * 1e-6;
    state_cycles = HOST_HZ / (PHI_HZ / scale);
    sub_cycles = HOST_HZ / (SUB_HZ / scale);
    bit_cycles = 32.0 * state_cycles;
    ee_write_cycles = (slow_eeprom ? EEPROM_WRITE_MAXIMUM_S : EEPROM_WRITE_TYPICAL_S) * HOST_HZ;
    if (states_per_block > 0.0) {
        block_states = states_per_block;
    }
    sci3.TDR3 = 0x100u;
    sci3.RDR3_read = rdr3_read;
    ssu.SSTDR = 0x100u;
    ssu.SSRDR_read = ssrdr_read;
    io.PDR1.BYTE = 0xff;
    io.PDR3.BYTE = 1;
    io_seen = io;
    g_state.randomState = random_state;
    /* Native counts, stored so that the struct writes put them big-endian. */
    g_state.dailySteps = bswap32(daily_steps);
    g_state.hourSteps = bswap32(hour_steps);
    begin_at = (double)begin;
    now = 0.0;
    horizon = 0.0;
    started = true;
    return pthread_create(&thread, NULL, walker_main, NULL);
}

/* Run the walker until its clock reaches host cycle `until`. */
void upstream_walker_run(uint64_t until)
{
    pthread_mutex_lock(&lock);
    if ((double)until > horizon) {
        horizon = (double)until;
    }
    walker_turn = true;
    pthread_cond_broadcast(&turned);
    while (walker_turn) {
        pthread_cond_wait(&turned, &lock);
    }
    pthread_mutex_unlock(&lock);
}

uint64_t upstream_walker_now(void) { return (uint64_t)now; }

/* A byte whose stop bit the walker's receiver samples at host cycle `at`. */
int upstream_walker_receive(uint64_t at, uint8_t byte)
{
    size_t next = (rx_tail + 1) % RX_CAPACITY;
    if (next == rx_head) {
        return -1;
    }
    rx[rx_tail].at = at;
    rx[rx_tail].byte = byte;
    rx_tail = next;
    return 0;
}

/* Take the bytes sent so far: the host cycle each began, and the byte. */
size_t upstream_walker_take(uint64_t *at, uint8_t *bytes, size_t capacity)
{
    size_t n = tx_count < capacity ? tx_count : capacity;
    for (size_t i = 0; i < n; i++) {
        at[i] = tx[i].at;
        bytes[i] = tx[i].byte;
    }
    memmove(tx, tx + n, (tx_count - n) * sizeof tx[0]);
    tx_count -= n;
    return n;
}

/* -1 while the session runs; then the walker's result, and its completion
 * action in bits 8-15. */
int upstream_walker_result(void)
{
    return finished ? (int)g_state.irResult | (int)completion << 8 : -1;
}

uint32_t upstream_walker_overruns(void) { return overruns; }

void upstream_walker_eeprom(uint8_t *out) { memcpy(out, eeprom, sizeof eeprom); }
