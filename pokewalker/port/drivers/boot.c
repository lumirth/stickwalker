#include <string.h>
#include "port_internal.h"
#include "project.h"
#include "pokewalker_host.h"
#include "record_io.h"
#include "application/pw_buzzer.h"
#include "application/pw_eeprom_m95512.h"
#include "application/pw_home.h"
#include "application/pw_main.h"
#include "application/pw_nt7508.h"
#include "application/pw_pedometer.h"
#include "application/pw_player_input.h"
#include "application/pw_power.h"
#include "application/pw_rtc.h"
#include "application/pw_selftest.h"
#include "application/pw_storage.h"
#include "startup/h8_resetprg.h"
#include "startup/h8_rominfo.h"
#include "support/lib_common.h"
#include "support/ir.h"
#include "support/scratch.h"

/* PersistentReset calls this upstream hook for a DeviceStatus. Use the
 * same storage as StatusRestoreFlags, independent of any link workspace. */
u8 *IrPayload(void)
{
  ScratchReset();
  return ScratchAlloc(sizeof(DeviceStatus));
}

static const u8 eeprom_signature[EEPROM_SIGNATURE_BYTES] = "nintendo";

void BootSignatureWrite(void)
{
  for (u8 index = 0; index < EEPROM_SIGNATURE_BYTES; index++) {
    EepromWriteByte(index, eeprom_signature[index]);
  }
}

u8 BootSignatureValid(void)
{
  for (u8 index = 0; index < EEPROM_SIGNATURE_BYTES; index++) {
    if (EepromReadByte(index) != eeprom_signature[index]) {
      return 0;
    }
  }
  return 1;
}

#define PW_PRNG_SEED_CROSS_RECORD 0x153
void PowerOnReset(void)
{
  u8 seed_bytes[4];
  memset(&g_state, 0, sizeof g_state);
  memset(&g_ui, 0, sizeof g_ui);
  memset(&g_work, 0, sizeof g_work);
  g_task = MainTick;
  g_state.flags.byte = SYSTEM_MODE_INTERACTIVE;
  g_state.events.byte = EVENT_UI_REFRESH;
  g_state.idleSeconds[IDLE_DISPLAY] = INTERACTIVE_DISPLAY_SECONDS;
  g_state.idleSeconds[IDLE_MOTION] = INTERACTIVE_MOTION_SECONDS;
  g_state.socialElapsedSeconds = 3600;
  MotionReset();
  if (!BootSignatureValid()) {
    /* Retail walkers get their identity at the factory; the Stick uses its
     * board identity. */
    DeviceStatus initial = {0};
    pw_host_device_id(initial.deviceId);
    EepromMirrorWrite(EEPROM_ID_PRIMARY, EEPROM_ID_BACKUP,
                      initial.deviceId, sizeof(initial.deviceId));
    initial.firmwareRevision = FIRMWARE_REVISION;
    EepromMirrorWrite(EEPROM_STATUS_PRIMARY, EEPROM_STATUS_BACKUP,
                      (u8 *)&initial, sizeof initial);
  }
  BootRestore();
  BeepInit();
  BeepSetOutputMode(g_state.save.volume);
  DisplayInit();
  RtcSetTime(g_state.save.rtcSeconds);
  pw_eeprom_read_raw(PW_PRNG_SEED_CROSS_RECORD, seed_bytes, 4);
  RandomSeed(pw_read_be32(seed_bytes));
  InputInit();
  InstallTask(MainTick);
  HomeInit();
  g_state.view = VIEW_HOME;
}

/* BootRestore can encounter a pending walk in an imported EEPROM.
 * Copy the full staged ranges, including padding, as raw EEPROM bytes. */
static void restore_pages(u16 source, u16 destination, unsigned bytes)
{
  u8 page[EEPROM_PAGE_BYTES];
  for (unsigned offset = 0; offset < bytes; offset += sizeof(page)) {
    pw_eeprom_read_raw(source + offset, page, sizeof(page));
    pw_eeprom_write_raw(destination + offset, page, sizeof(page));
  }
}

void CommitStagedWalk(void)
{
  enum {
    course_bytes = EEPROM_EVENTS - EEPROM_COURSE,
    record_bytes = EEPROM_WALK - EEPROM_OWN_RECORDS,
  };
  _Static_assert(EEPROM_COURSE_TEMP + course_bytes == EEPROM_CAPACITY,
                 "Staged course must end at the EEPROM boundary");
  _Static_assert(EEPROM_RECORD_TEMP + record_bytes == EEPROM_COURSE_TEMP,
                 "Staged records must end at the staged course");
  _Static_assert(course_bytes % EEPROM_PAGE_BYTES == 0 && record_bytes % EEPROM_PAGE_BYTES == 0,
                 "Staged ranges must hold complete pages");
  restore_pages(EEPROM_COURSE_TEMP, EEPROM_COURSE, course_bytes);
  restore_pages(EEPROM_RECORD_TEMP, EEPROM_OWN_RECORDS, record_bytes);
}

void DiagnosticsInit(void) { pw_host_fault("H8 factory diagnostics are unavailable"); }
void DiagnosticsUpdate(void) { pw_host_fault("H8 factory diagnostics are unavailable"); }
void DiagnosticsRender(void) { pw_host_fault("H8 factory diagnostics are unavailable"); }
void ThresholdInit(void) { pw_host_fault("H8 factory diagnostics are unavailable"); }
void ThresholdUpdate(void) { pw_host_fault("H8 factory diagnostics are unavailable"); }
void ThresholdRender(void) { pw_host_fault("H8 factory diagnostics are unavailable"); }
void ThresholdFailureRender(void) { pw_host_fault("H8 factory diagnostics are unavailable"); }
