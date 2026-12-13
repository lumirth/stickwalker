#include "ui.h"
#include "audio.h"
#include "controls.h"
#include "display.h"
#include "esp_mac.h"
#include "settings.h"
#include "pokewalker_host.h"
#include <stdio.h>
#include <string.h>

enum {
    SETTINGS_IDLE_US = 90000000,
    SETTINGS_ROWS = 6,
};

typedef enum { VIEW_PLAY, VIEW_SETTINGS, VIEW_CONTROLS, VIEW_DIODE, VIEW_RECOVERY } View;

static Settings settings;
static const char *const sound_names[SOUND_MODES] = {"Piezo", "Piezo+", "Speaker"};
static struct {
    View view;
    Controls draft;
    unsigned menu_row;
    unsigned control_row;
    bool redraw;
    LinkNotice notice;
    uint64_t notice_until;
    uint64_t last_activity;
    uint64_t next_page;
} ui = {.redraw = true};
static uint64_t preferences_due;
static bool screen_asleep;
static bool audio_wake_pending = true;
static char hardware_id[6];
static uint8_t button_levels;
static unsigned brightness = 100;
static uint8_t game_frame[PW_SCREEN_PIXELS];
static const unsigned brightness_steps[] = {2, 5, 10, 18, 28, 42, 64, 96, 155, 255};

static void style(void)
{
    display_style(settings.palette, settings.reverse, brightness);
}

static void enter_view(View view)
{
    button_levels = 0;
    controls_wait_release();
    ui.view = view;
    ui.last_activity = pw_host_now_us();
    ui.redraw = true;
    display_fill(0);
    if (view == VIEW_PLAY) audio_wake_pending = true;
}

static void battery_text(char text[24])
{
    Battery battery = board_battery();
    if (!battery.known) {
        snprintf(text, 24, "Unavailable");
        return;
    }
    static const struct { unsigned mv, percent; } scale[] = {
        {3300, 0}, {3600, 10}, {3720, 30}, {3820, 55}, {3990, 80}, {4200, 100},
    };
    unsigned percent = 0;
    if (battery.millivolts >= 4200) {
        percent = 100;
    } else {
        for (unsigned i = 1; i < sizeof(scale) / sizeof(*scale); ++i) {
            if (battery.millivolts >= scale[i - 1].mv && battery.millivolts < scale[i].mv) {
                unsigned voltage = battery.millivolts - scale[i - 1].mv;
                unsigned span = scale[i].mv - scale[i - 1].mv;
                unsigned gain = scale[i].percent - scale[i - 1].percent;
                percent = scale[i - 1].percent + voltage * gain / span;
                break;
            }
        }
    }
    snprintf(text, 24, "%u%% %u.%02u V", percent,
             battery.millivolts / 1000, (battery.millivolts % 1000) / 10);
}

static void row(unsigned index, unsigned selection, const char *label, const char *value, bool opens_page)
{
    unsigned y = 19 + index * 12;
    bool selected = index == selection;
    display_rect(4, y, 232, 11, selected ? 3 : 0);
    display_text(9, y + 2, label, selected ? 0 : 3);
    if (opens_page) display_text(226, y + 2, ">", selected ? 0 : 3);
    if (value) {
        display_text(118, y + 2, value, selected ? 0 : 3);
    }
}

// Side of the BPV10NF, flat on top, and a head-on view of the
// connector. The highlighted column sits beside the onboard emitter.
static void diode(bool check)
{
    display_fill(0);
    display_rect(0, 0, SCREEN_W, 16, 3);
    display_text(9, 4, check ? "Check diode wiring" : "BPV10NF diode guide", 0);
    display_text(9, 23, "Screen up. Use the leftmost pair.", 3);

    display_rect(18, 51, 43, 22, 3);
    display_rect(15, 54, 3, 16, 3);
    display_rect(13, 57, 2, 10, 3);
    display_rect(56, 73, 5, 3, 3);
    display_rect(20, 53, 17, 2, 1);
    display_rect(24, 60, 2, 4, 0);
    display_rect(41, 60, 2, 4, 0);
    display_rect(30, 64, 2, 2, 0);
    display_rect(35, 64, 2, 2, 0);
    display_rect(32, 66, 3, 2, 0);
    display_rect(58, 38, 2, 10, 3);
    for (int i = 0; i < 4; ++i) display_rect(55 + i, 43 + i, 8 - 2 * i, 2, 3);
    display_text(79, 51, "G5", 3);
    display_text(76, 68, "GND", 3);

    display_rect(123, 39, 106, 52, 3);
    display_rect(125, 41, 102, 48, 1);
    display_rect(125, 49, 102, 2, 3);
    display_rect(142, 54, 9, 5, 3);
    display_rect(145, 55, 3, 3, 0);
    display_rect(130, 62, 92, 23, 3);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 8; ++i)
            display_rect(134 + i * 11, 65 + j * 11, 7, 6, 0);
        int y = 55 + j * 16;
        display_rect(61, y, 12, 2, 3);
        display_rect(97, y, 11, 2, 3);
        display_rect(108, y, 2, 14 - j * 5, 3);
        display_rect(110, 67 + j * 11, 24, 2, 3);
        display_rect(136, 66 + j * 11, 3, 4, 2);
    }
    display_text(9, 100, "Flat edge to G5. Other leg to GND.", 3);
    display_text(9, 116, check ? "Separate the legs and try again." :
                               "Aim the diode from about 5 cm away.", 3);
}

static void show_game(void)
{
    if (ui.notice == CHECK_DIODE) {
        diode(true);
    } else if (ui.notice == SAVE_FAILED || ui.notice == CHECK_PARTNER) {
        display_fill(0);
        display_rect(0, 0, SCREEN_W, 16, 3);
        display_text(9, 4, "Connect", 0);
        if (ui.notice == CHECK_PARTNER) {
            display_text(9, 31, "This Stick kept its previous save.", 3);
            display_text(9, 53, "Your partner may have saved.", 3);
            display_text(9, 67, "Check both devices before retrying.", 3);
        } else {
            display_text(9, 31, "Could not save on this Stick.", 3);
            display_text(9, 53, "Check the save in Desktop", 3);
            display_text(9, 67, "before trying again.", 3);
        }
    } else {
        display_game(game_frame);
        if (ui.notice == REPLY_FAILED) {
            display_rect(0, 0, SCREEN_W, 16, 3);
            display_text(9, 4, "Saved here. Check the other device.", 0);
        }
    }
}

static void draw_page(void)
{
    if (ui.view == VIEW_DIODE) {
        diode(false);
        return;
    }
    display_fill(0);
    if (ui.view == VIEW_RECOVERY) {
        display_text(9, 10, "Stickwalker", 3);
        display_text(203, 10, hardware_id, 3);
        display_text(9, 34, "Couldn't load your save.", 3);
        display_text(9, 49, "Connect to Stickwalker Desktop.", 3);
        return;
    }
    display_rect(0, 0, SCREEN_W, 16, 3);
    display_text(9, 4, ui.view == VIEW_CONTROLS ? "Controls" : "Stick Settings", 0);
    display_text(203, 4, hardware_id, 0);
    if (ui.view == VIEW_CONTROLS) {
        row(0, ui.control_row, "Buttons", controls_layout(&ui.draft), false);
        for (unsigned i = 0; i < 3; ++i) {
            row(i + 1, ui.control_row, controls_gesture(&ui.draft, i),
                controls_action(&ui.draft, i), false);
        }
        row(4, ui.control_row, "Apply and close", NULL, false);
        row(5, ui.control_row, "Back", NULL, false);
    } else {
        row(0, ui.menu_row, "Controls", controls_layout(&settings.controls), true);
        row(1, ui.menu_row, "Orientation", settings.reverse ? "Right side down" : "Left side down", false);
        row(2, ui.menu_row, "Palette", palette_names[settings.palette], false);
        row(3, ui.menu_row, "Sound", sound_names[settings.sound], false);
        row(4, ui.menu_row, "Diode guide", NULL, true);
        row(5, ui.menu_row, "Back to game", NULL, false);
    }
    char battery[24];
    battery_text(battery);
    display_rect(0, 119, SCREEN_W, 16, 3);
    display_text(9, 123, battery, 0);
    uint8_t hour, minute;
    if (pw_clock_time(&hour, &minute)) {
        char clock[8];
        snprintf(clock, sizeof(clock), "%02u:%02u", hour, minute);
        display_text(198, 123, clock, 0);
    }
}

static void close_settings(bool timed_out)
{
    // A power-on reset discards the retained checkpoint, so keep recent steps.
    pw_save_changes();
    enter_view(VIEW_PLAY);
    style();
    show_game();
    if (timed_out) {
        pw_sleep_screen();
    } else {
        pw_keep_awake();
        if (pw_sound_enabled()) audio_prepare();
    }
}

static void depleted_shutdown(void)
{
    audio_off();
    display_power(false);
    if (!ui_recovering()) {
        pw_save();
    }
    board_shutdown();
    // External power arrived before shutdown took effect.
    audio_wake_pending = true;
    screen_asleep = false;
    if (!ui_recovering()) pw_wake_screen();
}

static void menu_action(uint8_t action)
{
    if (ui.view == VIEW_DIODE) {
        enter_view(VIEW_SETTINGS);
    } else if (ui.view == VIEW_CONTROLS) {
        if (action == LEFT) {
            ui.control_row = (ui.control_row + 5) % 6;
        } else if (action == RIGHT) {
            ui.control_row = (ui.control_row + 1) % 6;
        } else if (action == CENTER) {
            if (ui.control_row == 0) {
                ui.draft.layout = (ui.draft.layout + 1) % CONTROL_LAYOUTS;
            } else if (ui.control_row < 4) {
                controls_cycle(&ui.draft, ui.control_row - 1);
            } else if (ui.control_row == 4) {
                settings.controls = ui.draft;
                ui_flush_settings();
                close_settings(false);
            } else {
                enter_view(VIEW_SETTINGS);
            }
        }
    } else if (action == LEFT) {
        ui.menu_row = (ui.menu_row + SETTINGS_ROWS - 1) % SETTINGS_ROWS;
    } else if (action == RIGHT) {
        ui.menu_row = (ui.menu_row + 1) % SETTINGS_ROWS;
    } else if (action == CENTER) {
        switch (ui.menu_row) {
        case 0:
            enter_view(VIEW_CONTROLS);
            ui.draft = settings.controls;
            ui.control_row = 0;
            break;
        case 1:
            settings.reverse = !settings.reverse;
            ui_flush_settings();
            break;
        case 2:
            settings.palette = (settings.palette + 1) % PALETTES;
            ui_flush_settings();
            break;
        case 3:
            settings.sound = (settings.sound + 1) % SOUND_MODES;
            audio_mode(settings.sound);
            ui_flush_settings();
            if (pw_sound_enabled()) audio_preview();
            break;
        case 4:
            enter_view(VIEW_DIODE);
            break;
        case 5:
            close_settings(false);
            break;
        }
    }
    style();
    ui.redraw = true;
}

uint8_t pw_host_buttons(void)
{
    return ui.view == VIEW_PLAY ? button_levels : 0;
}

void ui_link_notice(LinkNotice notice)
{
    if (ui.notice != LINK_OK && ui.view == VIEW_PLAY) display_fill(0);
    ui.notice = notice;
    ui.notice_until = pw_host_now_us() + 3000000;
}

void pw_host_present(const uint8_t pixels[PW_SCREEN_PIXELS])
{
    memcpy(game_frame, pixels, sizeof(game_frame));
    if (ui.notice == REPLY_FAILED ? pw_host_now_us() >= ui.notice_until :
        ui.notice != LINK_OK && !pw_showing_ir_result()) ui_link_notice(LINK_OK);
    if (ui.view == VIEW_PLAY) show_game();
}

void pw_host_display_sleep(bool asleep)
{
    if (ui.view == VIEW_PLAY) {
        screen_asleep = asleep;
        if (asleep) {
            audio_off();
            board_motion(MOTION_FIFO);
        }
        audio_wake_pending = !asleep;
        display_power(!asleep);
    }
}

void pw_host_contrast(uint8_t setting)
{
    unsigned next = setting < 10 ? setting : 5;
    brightness = brightness_steps[next];
    style();
}

uint64_t pw_host_tone(uint32_t frequency, uint8_t volume)
{
    if (screen_asleep || ui.view != VIEW_PLAY) {
        return pw_host_now_us();
    }
    return audio_tone(frequency, volume);
}

void pw_host_fault(const char *message)
{
    (void)message;
    enter_view(VIEW_RECOVERY);
    audio_off();
    screen_asleep = false;
    ui.redraw = true;
}

void ui_read_settings(ManagementSettings *out)
{
    settings_export(&settings, out);
}

bool ui_flush_settings(void)
{
    if (!settings_save(&settings)) return false;
    preferences_due = 0;
    return true;
}

void ui_identify(void)
{
    if (screen_asleep) {
        board_motion_drain();
        if (!ui_recovering()) {
            pw_tick();
            pw_wake_screen();
        }
        screen_asleep = false;
        audio_wake_pending = true;
        display_power(true);
    }
    ui.last_activity = pw_host_now_us();
    if (!ui_recovering()) pw_keep_awake();
}

bool ui_apply_settings(const ManagementSettings *next)
{
    if (!settings_import(&settings, next)) return false;
    if (!(next->palette & MANAGE_PALETTE_ONLY)) ui.draft = settings.controls;
    style();
    ui.redraw = true;
    ui_identify();
    preferences_due = pw_host_now_us() + 300000;
    return true;
}

bool ui_recovering(void)
{
    return ui.view == VIEW_RECOVERY;
}

bool ui_asleep(void)
{
    return screen_asleep;
}

void ui_init(bool nvs_ready)
{
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);
    snprintf(hardware_id, sizeof(hardware_id), "#%02X%02X", mac[4], mac[5]);
    controls_wait_release();
    settings_load(&settings, nvs_ready);
    style();
    ui.last_activity = pw_host_now_us();
}

void ui_restart(void)
{
    ui.notice = LINK_OK;
    screen_asleep = false;
    board_motion(MOTION_LIVE);
    enter_view(VIEW_PLAY);
    display_power(true);
}

void ui_input(Switches switches, uint64_t now)
{
    if (preferences_due && now >= preferences_due && !ui_flush_settings()) {
        preferences_due = now + 5000000;
    }
    if (!screen_asleep) display_power(true);
    if (board_battery().depleted) depleted_shutdown();
    if (screen_asleep) board_motion_drain();
    if (ui_recovering()) return;

    bool playing = ui.view == VIEW_PLAY;
    if (switches.pressed && playing && !screen_asleep && pw_sound_enabled()) audio_prepare();
    if (switches.pressed || switches.released) ui.last_activity = now;
    button_levels = controls_read(&settings.controls, switches, now, playing, screen_asleep);
    if (button_levels == CONTROL_WAKE) {
        button_levels = 0;
        pw_tick(); // Credit the partial pocket batch before the first awake frame.
        screen_asleep = false;
        audio_wake_pending = true;
        pw_wake_screen();
        display_power(true);
    } else if (button_levels == CONTROL_SETTINGS) {
        enter_view(VIEW_SETTINGS);
        ui.menu_row = 0;
        audio_off();
    } else if (!playing) {
        if (now - ui.last_activity >= SETTINGS_IDLE_US) {
            close_settings(true);
        } else if (button_levels) {
            menu_action(button_levels);
        }
    }
    if (ui.view != VIEW_PLAY) pw_keep_awake();
}

uint64_t ui_render(uint64_t now)
{
    uint64_t deadline = UINT64_MAX;
    if (ui.view != VIEW_PLAY) {
        if (ui.redraw || now >= ui.next_page) {
            draw_page();
            ui.next_page = now + 1000000;
            ui.redraw = false;
        }
        deadline = ui.next_page;
    }
    if (!screen_asleep) {
        uint64_t display = display_tick();
        if (display < deadline) deadline = display;
    }
    if (audio_wake_pending && board_audio_ready()) {
        audio_wake_pending = false;
        if (ui.view == VIEW_PLAY && pw_sound_enabled()) audio_prepare();
    }
    uint64_t audio = audio_tick(pw_sound_playing());
    return audio < deadline ? audio : deadline;
}
