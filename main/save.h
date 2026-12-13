#pragma once

#include <stdbool.h>

enum { EEPROM_SIZE = 65536 };

bool save_open(void);
void save_maintain(void);
bool save_begin_import(bool recovery);
bool save_finish_import(void);
bool save_cancel_import(void);
bool save_commit(void);
