#pragma once

#include <stdbool.h>

enum { EEPROM_SIZE = 65536 };

bool save_open(void);
// True while another idle slice can help prepare the journal.
bool save_maintain(void);
bool save_begin_import(bool recovery);
bool save_finish_import(void);
bool save_cancel_import(void);
bool save_commit(void);
