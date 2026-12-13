#pragma once
#include "board.h"
#include "management.h"

void ui_init(bool nvs_ready);
bool ui_recovering(void);
bool ui_asleep(void);
void ui_restart(void);
void ui_identify(void);
typedef enum { LINK_OK, CHECK_DIODE, SAVE_FAILED, CHECK_PARTNER, REPLY_FAILED } LinkNotice;
void ui_link_notice(LinkNotice notice);
void ui_input(Switches switches, uint64_t now);
uint64_t ui_render(uint64_t now);
void ui_read_settings(ManagementSettings *out);
bool ui_apply_settings(const ManagementSettings *next);
bool ui_flush_settings(void);
