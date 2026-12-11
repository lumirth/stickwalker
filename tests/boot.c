/* Run the original BootRestore against the port's mirrored EEPROM and page copies. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "project.h"
#include "pokewalker_host.h"
#include "application/pw_buzzer.h"
#include "application/pw_eeprom_m95512.h"
#include "application/pw_home.h"
#include "application/pw_nt7508.h"
#include "application/pw_selftest.h"
#include "application/pw_storage.h"

static u8 image[EEPROM_CAPACITY];
static u8 expected[EEPROM_CAPACITY];

void pw_host_eeprom_read(u16 address, void *out, size_t length)
{
  assert(address + length <= sizeof(image));
  memcpy(out, image + address, length);
}

bool pw_host_eeprom_write(u16 address, const void *bytes, size_t length)
{
  assert(address + length <= sizeof(image));
  bool changed = memcmp(image + address, bytes, length) != 0;
  memcpy(image + address, bytes, length);
  return changed;
}

void pw_host_fault(const char *message)
{
  fprintf(stderr, "%s\n", message);
  abort();
}

void BeepSetOutputMode(u8 mode) { (void)mode; }
void DisplaySetContrast(u8 contrast) { (void)contrast; }

static unsigned failures;
void BeepLoadScore(u8 score)
{
  assert(score == SCORE_FAILURE);
  failures++;
}

static void check_connect(bool paired)
{
  memcpy(expected, image, sizeof(image));
  assert(!!(g_state.flags.byte & SYSTEM_REGISTERED) == paired);
  g_state.events.byte = EVENT_IR_REQUEST | EVENT_MOTION;
  g_state.view = 0xff;
  TryBeginIr();
  assert(g_state.events.byte == (EVENT_UI_REFRESH | EVENT_MOTION));
  assert(g_state.view == VIEW_HOME && failures == (unsigned)paired);
  assert(memcmp(image, expected, sizeof(image)) == 0);
}

void RadarChooseEncounter(void);

static void check_course_threshold(void)
{
  Course course = {0};
  course.encounterStepsLe[0] = 0x1234;
  course.encounterChance[0] = 100;
  memcpy(image + EEPROM_COURSE + offsetof(CourseResources, values), &course, sizeof(course));
  g_state.save.bonusCourse = 0;
  g_state.dailySteps = 0x1233;
  RadarChooseEncounter();
  assert(g_ui.view.radar.encounter == 3);
  g_state.dailySteps++;
  RadarChooseEncounter();
  assert(g_ui.view.radar.encounter == 1);
}

int main(void)
{
  memset(image, 0xff, sizeof(image));
  BootRestore();
  assert(BootSignatureValid());
  assert(!g_state.flags.bits.registered);
  check_connect(false);

  DeviceStatus paired = {.registered = 1, .hasPokemon = 1, .trainerIdLe = 12345};
  EepromMirrorWrite(EEPROM_STATUS_PRIMARY, EEPROM_STATUS_BACKUP, (u8 *)&paired, sizeof(paired));
  for (unsigned i = EEPROM_RECORD_TEMP; i < sizeof(image); ++i) {
    image[i] = (u8)(i ^ (i >> 8));
  }
  u8 pending = WALK_COMMIT_PENDING;
  EepromMirrorWrite(EEPROM_COMMIT_PRIMARY, EEPROM_COMMIT_BACKUP, &pending, 1);
  memcpy(expected, image, sizeof(image));
  /* Retail recovery copies 82 course pages and five trainer pages. */
  memcpy(expected + EEPROM_COURSE, image + EEPROM_COURSE_TEMP, 82 * 128);
  memcpy(expected + EEPROM_OWN_RECORDS, image + EEPROM_RECORD_TEMP, 5 * 128);
  expected[EEPROM_COMMIT_PRIMARY] = expected[EEPROM_COMMIT_BACKUP] = 0;
  expected[EEPROM_COMMIT_PRIMARY + 1] = expected[EEPROM_COMMIT_BACKUP + 1] = 1;
  BootRestore();
  assert(g_state.flags.bits.registered && g_state.flags.bits.hasPokemon);
  assert(memcmp(image, expected, sizeof(image)) == 0);

  /* The next boot must leave the live course alone. */
  image[EEPROM_COURSE] ^= 1;
  expected[EEPROM_COURSE] ^= 1;
  BootRestore();
  assert(memcmp(image, expected, sizeof(image)) == 0);
  check_connect(true);
  check_course_threshold();
  puts("Blank save and pending walk recovered, pairing intact on next boot");
}
