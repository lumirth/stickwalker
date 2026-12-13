#include "outcome.h"
#include <stddef.h>
#include <string.h>

// Offsets from the H8 EEPROM map, DeviceStatus, WalkData and CourseResources.
// Use raw bytes here. These checks have to catch a bad field swap in either
// direction, including one that would disappear on a round trip.
enum {
    AT_STATUS = 0xed,
    AT_SAVE = 0x156,
    AT_COURSE = 0x8f00,
    AT_EVENTS = 0xb800,
    AT_OWN = 0xcc00,
    AT_WALK = 0xce80,
    AT_RECORD_TEMP = 0xd480,
    AT_COURSE_TEMP = 0xd700,
    AT_FRIENDS = 0xde24,
    AT_INFO = 0xf6c0
};

#define MATCH(expr, message)                                                                       \
    do {                                                                                           \
        if (!(expr))                                                                               \
            return message;                                                                        \
    } while (0)
#define SAME(a, b, n, message) MATCH(!memcmp((a), (b), (n)), message)
static bool clear(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (p[i])
            return false;
    return true;
}

// The Game Card can finish Collect or Return before the walker
// even sees the closing command. Judge its inbox independently.
const char *console_received(const HgssJob *j, const uint8_t *before) {
    MATCH(j->mode != DS_RESET, "reset has no status transfer");
    SAME(j->device, before + AT_STATUS, 100, "status or identity delivered to the cartridge");
    SAME(j->device + 100, before + AT_SAVE, 4, "lifetime steps on console");
    if (j->mode != DS_SEND) {
        uint8_t expected[sizeof(j->walk)];
        memcpy(expected, before + AT_WALK, sizeof(expected));
        memcpy(expected + 10, before + AT_SAVE + 14, 2);
        if (j->mode == DS_UPDATE) {
            // The console has already uploaded both temporary blocks by
            // the time it asks for WalkData. Its final pages alias them.
            memcpy(expected + (AT_RECORD_TEMP - AT_WALK), j->record, sizeof(j->record));
            memcpy(expected + (AT_COURSE_TEMP - AT_WALK), j->course,
                   AT_WALK + sizeof(expected) - AT_COURSE_TEMP);
        }
        SAME(j->walk, expected, sizeof(expected),
             "walk, Watts, gifts and diary delivered to console");
        if (j->mode != DS_COLLECT)
            SAME(j->events, before + AT_EVENTS, sizeof(j->events), "event resources on console");
        if (j->mode != DS_UPDATE)
            SAME(j->friends, before + AT_FRIENDS, sizeof(j->friends), "visitor history on console");
        if (j->mode == DS_RETURN)
            SAME(j->name, before + AT_COURSE, sizeof(j->name), "returning companion on console");
    }
    return NULL;
}

const char *console_outcome(const HgssJob *j, const uint8_t *before, const uint8_t *after) {
    const uint8_t *s = after + AT_STATUS;
    if (j->mode == DS_RESET) {
        MATCH(clear(s, 16) && clear(s + 72, 20) && clear(s + 96, 8), "release registration");
        SAME(s + 16, before + 0x83, 40, "retain factory identity");
        SAME(s + 56, before + AT_STATUS + 56, 16, "retain event receipts");
        SAME(after + AT_EVENTS, before + AT_EVENTS, sizeof(j->events), "retain event data");
        MATCH(clear(after + AT_SAVE, 8) && clear(after + AT_SAVE + 12, 8), "reset progress");
        MATCH((after[AT_SAVE + 23] & 0x7f) == 0x24, "default contrast and volume");
        MATCH(clear(after + AT_WALK, sizeof(j->walk)), "reset walk");
        MATCH(clear(after + AT_FRIENDS, sizeof(j->friends)), "reset friends");
        return NULL;
    }
    const char *error = console_received(j, before);
    if (error)
        return error;
    SAME(s + 16, before + AT_STATUS + 16, 40, "walker identity");
    SAME(after + AT_SAVE, before + AT_SAVE, 4, "lifetime steps on walker");
    if (j->mode != DS_SEND)
        SAME(after + 0x280, before + 0x280, sizeof(j->resources), "retained menu graphics");
    MATCH(clear(after + AT_WALK + 12, 100), "clear returned inventory exactly once");
    if (j->mode == DS_SEND || j->mode == DS_UPDATE) {
        if (j->mode == DS_SEND)
            SAME(after + 0x280, j->resources, sizeof(j->resources), "first pairing graphics");
        SAME(s, j->trainer, 16, "trainer and game identity");
        SAME(s + 72, j->trainer + 72, 18, "trainer name");
        SAME(s + 92, j->trainer + 92, 2, "peer and console levels");
        SAME(after + AT_COURSE, j->course, sizeof(j->course), "active course");
        SAME(after + AT_OWN, j->record, sizeof(j->record), "trainer house record");
        SAME(after + AT_OWN + 8, s + 16, 40, "trainer house walker identity");
        MATCH((s[91] & 7) == 3, "start a walk with pairing intact");
        MATCH(after[AT_WALK + 0x8c + 132] == 0x19, "walk-start diary entry");
    } else {
        SAME(s + 12, before + AT_STATUS + 12, 4, "retain trainer registration");
        MATCH(clear(after + AT_SAVE + 14, 2), "consume collected Watts");
        if (j->mode == DS_RETURN) {
            MATCH((s[91] & 7) == 1 && clear(after + AT_COURSE, 16),
                  "end walk and retain registration");
            MATCH(clear(after + AT_FRIENDS, sizeof(j->friends)), "clear returned trainer records");
            MATCH(clear(after + AT_EVENTS, sizeof(j->events)), "clear returned event data");
            for (unsigned k = 0; k < 24; ++k)
                MATCH(!after[AT_WALK + 0x8c + k * 136 + 132], "clear returned diary actions");
        } else {
            SAME(s, before + AT_STATUS, 96, "collection retains registration and walk");
            SAME(after + AT_COURSE, before + AT_COURSE, sizeof(j->course),
                 "collection retains companion");
            SAME(after + AT_FRIENDS, before + AT_FRIENDS, sizeof(j->friends),
                 "collection retains visitors");
        }
    }
    return NULL;
}

const char *visitor_outcome(const uint8_t *host, const uint8_t *visitor) {
    SAME(host + AT_FRIENDS, visitor + AT_OWN, 548, "visitor trainer record");
    SAME(host + AT_FRIENDS + 8, visitor + AT_STATUS + 16, 40, "visitor identity");
    SAME(host + 0xf400, visitor + AT_COURSE + 0x2be, 384, "visitor animation");
    SAME(host + 0xf580, visitor + AT_COURSE + 0xa3e, 320, "visitor name raster");
    SAME(host + AT_INFO + 8, visitor + AT_STATUS, 4, "visitor compatibility");
    SAME(host + AT_INFO + 12, visitor + AT_STATUS + 8, 2, "visitor game version");
    SAME(host + AT_INFO + 14, visitor + AT_COURSE, 2, "visitor species");
    SAME(host + AT_INFO + 16, visitor + AT_COURSE + 16, 22, "visitor nickname");
    SAME(host + AT_INFO + 38, visitor + AT_STATUS + 72, 16, "visitor trainer");
    return NULL;
}

const char *meeting_outcome(const uint8_t *before, const uint8_t *after, const uint8_t *visitor) {
    SAME(after + AT_STATUS, before + AT_STATUS, 96, "retain local identity");
    SAME(after + AT_OWN, before + AT_OWN, 548, "retain local trainer house record");
    SAME(after + AT_FRIENDS + 548, before + AT_FRIENDS, 9 * 548, "rotate visitor history once");
    SAME(after + AT_SAVE, before + AT_SAVE, 4, "retain lifetime steps");
    SAME(after + AT_SAVE + 14, before + AT_SAVE + 14, 2, "retain Watts");
    return visitor_outcome(after, visitor);
}

// Both participants started fresh walks on the same synthetic course.
const char *visit_outcome(const uint8_t *before, const uint8_t *after, const uint8_t *visitor) {
    const char *problem = meeting_outcome(before, after, visitor);
    if (problem) return problem;
    SAME(after + AT_INFO, "\0\0\0\0\0\0", 6, "daily and hourly visitor steps");
    SAME(after + AT_WALK + 72, "\x6d\0\0\0\0\0\0\0", 8, "first visitor gift exactly once");
    MATCH(after[AT_WALK + 0x8c + 136 + 132] == 10, "gift entry after departure in diary");
    return NULL;
}
