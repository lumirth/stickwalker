#ifndef STICKWALKER_POKEWALKER_HOST_H
#define STICKWALKER_POKEWALKER_HOST_H

#include "pokewalker.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif


#pragma pack(push, 8)
typedef struct {
  uint64_t calendar_us;
  uint32_t daily_steps;
  uint32_t hour_steps;
  uint32_t social_elapsed_seconds;
  uint32_t random_state;
  uint8_t save[24];
  uint8_t rollover_hour_bcd;
  uint8_t present;
  uint8_t reserved[6];
} PwRuntimeState;

uint64_t pw_host_now_us(void);
/* RTC-backed elapsed calendar time; scheduling uses pw_host_now_us(). */
uint64_t pw_host_calendar_us(void);
/* Latest timestamp available for chronological replay; live hosts return now. */
uint64_t pw_host_acceleration_until(void);
/* Signed acceleration at 64 counts/g, at a monotonic game-sample timestamp. */
bool pw_host_acceleration(uint64_t sample_us, int8_t xyz[3]);
enum { CENTER = 2, LEFT = 4, RIGHT = 8 };
/* Current levels and brief presses use CENTER, LEFT and RIGHT. */
uint8_t pw_host_buttons(void);
void pw_host_present(const uint8_t pixels[PW_SCREEN_PIXELS]);
void pw_host_display_sleep(bool asleep);
void pw_host_contrast(uint8_t setting);
/* The returned monotonic time anchors a cold first note after silent startup.
 * UINT64_MAX reports an unavailable output. */
uint64_t pw_host_tone(uint32_t frequency_millihz, uint8_t volume);
bool pw_host_battery_low(void);

void pw_host_eeprom_read(uint16_t address, void *out, size_t length);
bool pw_host_eeprom_write(uint16_t address, const void *bytes, size_t length);
bool pw_host_commit(void);

/* Connect owns the EEPROM image until the terminal command or rollback.
 * Stage changes between turns, then publish them with the new runtime. */
bool pw_host_exchange_begin(void);
bool pw_host_exchange_step(void);
bool pw_host_exchange_end(bool publish);

/* A burst carries wire bytes, including the transport XOR. Receive returns
 * a byte count, zero on idle, or a negative result. The timeout limits
 * waiting for the first character. Always finish a burst already underway. */
enum { PW_IR_CANCELLED = -1, PW_IR_INVALID = -2, PW_IR_CAPACITY = 144 };
/* Start and stop once per attempt. Report a failed reservation even
 * when the Stick cannot safely send its first probe. */
bool pw_host_ir_start(bool storage_ready);
bool pw_host_ir_cancel(void);
/* Wait in our own turn for the players to finish aiming. */
bool pw_host_ir_send(const uint8_t *wire, unsigned count, unsigned settle_ms);
int pw_host_ir_receive(uint8_t wire[PW_IR_CAPACITY], uint32_t timeout_us);
/* Handoff to the UI. A locally saved exchange can still lose its
 * last transmission. A remote action can precede our final receive. */
typedef enum {
  PW_IR_UNCHANGED,
  PW_IR_CHECK_PARTNER,
  PW_IR_SAVED,
  PW_IR_REPLY_FAILED,
} PwIrOutcome;
void pw_host_ir_stop(uint8_t result, PwIrOutcome outcome, bool save_error);

/* The applied calendar timestamp is the last whole second reflected in state. */
bool pw_host_runtime_load(PwRuntimeState *state);
void pw_host_runtime_checkpoint(const PwRuntimeState *state);
void pw_host_device_id(uint8_t out[40]);
void pw_host_fault(const char *message);

#pragma pack(pop)

#ifdef __cplusplus
}
static_assert(sizeof(PwRuntimeState) == 56, "Runtime checkpoint layout");
#else
_Static_assert(sizeof(PwRuntimeState) == 56, "Runtime checkpoint layout");
#endif
#endif
