#pragma once

#include <stdbool.h>

bool save_open(void);
bool save_begin_import(bool recovery);
bool save_finish_import(void);
bool save_cancel_import(void);
bool save_commit(void);
