#pragma once
#include "hgss.h"

// All inputs come from the participants after the exchange. No frame parser,
// radio or access to the receiver's private variables. NULL means a match.
// The two images are unmodified 64 KiB exports, in EEPROM byte order.
const char *console_received(const HgssJob *, const uint8_t *before);
const char *console_outcome(const HgssJob *, const uint8_t *before, const uint8_t *after);
const char *visitor_outcome(const uint8_t *host, const uint8_t *visitor);
const char *meeting_outcome(const uint8_t *before, const uint8_t *after, const uint8_t *visitor);
const char *visit_outcome(const uint8_t *before, const uint8_t *after, const uint8_t *visitor);
