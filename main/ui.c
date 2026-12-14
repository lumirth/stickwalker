#include "ui.h"
#include "audio.h"
#include "controls.h"
#include "infrared/diode.h"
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
    bool save_failed;
    Diode diode;
    uint64_t probe_at;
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
    ui.diode = DIODE_OFF;
    ui.probe_at = 0;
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

// Original 16 × 16 artwork, bit 15 on the left.
static const uint16_t icons[][16] = {
    [DIODE_MISSING] = {
        0x0000, 0x0078, 0x0084, 0x0102, 0x0102, 0x0102, 0x0102, 0x01fe,
        0x0048, 0x0048, 0x4448, 0x2848, 0x1048, 0x2848, 0x4400, 0x0000,
    },
    [DIODE_REVERSED] = {
        0x0000, 0x0078, 0x00fc, 0x01f6, 0x01f6, 0x01fe, 0x01fe, 0x01fe,
        0x0048, 0x2048, 0x7c48, 0x2048, 0x0048, 0x0848, 0x7c00, 0x0800,
    },
    [DIODE_READY] = {
        0x0000, 0x0078, 0x00fc, 0x01f6, 0x01f6, 0x01fe, 0x01fe, 0x01fe,
        0x0048, 0x0048, 0x0048, 0x0048, 0x0048, 0x0048, 0x0000, 0x0000,
    },
};

static void icon(int x, int y, Diode state, unsigned ink, unsigned paper)
{
    for (int j = 0; j < 16; ++j)
        for (int i = 0; i < 16; ++i)
            display_rect(x + i, y + j, 1, 1, icons[state][j] & (0x8000 >> i) ? ink : paper);
}

// Only the foreground outside a conversation can borrow the socket.
// Draw in the unused 24-pixel margin nearest G5, even after rotation.
static uint64_t check_diode(uint64_t now)
{
    bool guide = ui.view == VIEW_DIODE;
    bool show = !screen_asleep && (guide || (ui.view == VIEW_PLAY && !ui.save_failed &&
                                             pw_connect_prompt()));
    if (show && ui.probe_at > now) return ui.probe_at;
    if (!show && !ui.probe_at) return UINT64_MAX;
    Diode next = show ? diode_check(now) : DIODE_OFF;
    if (guide) {
        if (next != ui.diode) ui.redraw = true;
    } else if (ui.view == VIEW_PLAY && !ui.save_failed &&
               (next != ui.diode || ui.redraw)) {
        ui.redraw = false;
        bool problem = next == DIODE_MISSING || next == DIODE_REVERSED;
        icon(4, 4, problem && !settings.reverse ? next : DIODE_OFF, 3, 0);
        icon(SCREEN_W - 20, SCREEN_H - 20, problem && settings.reverse ? next : DIODE_OFF, 3, 0);
    }
    ui.diode = next;
    ui.probe_at = show ? now + 250000 : 0;
    return show ? ui.probe_at : UINT64_MAX;
}

// Lead and socket ends, in the same orientation as the Desktop guide.
static void diode(void)
{
    display_fill(0);
    display_rect(0, 0, SCREEN_W, 16, 3);
    static const char *const advice[] = {"", "Insert diode", "Check legs", "Ready"};
    display_text(9, 4, "BPV10NF", 0);
    icon(130, 0, ui.diode, 0, 3);
    display_text(152, 4, advice[ui.diode], 0);
    // BPV10NF at 9 px/mm. Clip the 5.75 mm rim at the 5 mm barrel.
    enum { radius = 26, flat = 22 };
    int half_width = radius;
    for (int y = 0; y <= radius; ++y) {
        // Include pixel centers within half a pixel of the outline.
        while (half_width * half_width + y * y > radius * (radius + 1)) --half_width;
        int left = half_width > flat ? flat : half_width;
        display_rect(65 - left, 49 - y, left + half_width + 1, 1, 3);
        if (y) display_rect(65 - left, 49 + y, left + half_width + 1, 1, 3);
    }
    display_text(9, 46, "Flat", 3);
    display_rect(35, 49, 6, 1, 3);

    // Stick end at 2.75 px/mm, with 7 px between pins.
    display_rect(143, 36, 4, 32, 2);
    display_rect(146, 19, 38, 66, 3);
    display_rect(147, 20, 36, 64, 1);
    display_rect(158, 20, 1, 64, 3);
    display_rect(163, 65, 6, 9, 3);
    display_rect(164, 68, 4, 4, 0);
    display_rect(163, 30, 6, 9, 3);
    for (int i = 0; i < 3; ++i) display_rect(161, 45 + 5 * i, 6, 3, 3);
    display_rect(169, 24, 15, 56, 3);
    for (int i = 0; i < 2; ++i) {
        int leg = 54 + 22 * i;
        int pin = 173 + 7 * i;
        display_rect(leg - 3, 47, 6, 5, 0);
        display_rect(leg, 52, 1, 36, 2);
        for (int j = 0; j < 8; ++j)
            display_rect(pin - 2, 74 - j * 7, 4, 4, j ? 1 : 0);
        display_rect(pin, 78, 1, 9, 2);
        display_rect(i ? pin : pin - 9, 86, 10, 1, 2);
    }
    display_text(48, 90, "G5", 3);
    display_text(68, 90, "GND", 3);
    display_text(155, 90, "G5", 3);
    display_text(181, 90, "GND", 3);
    display_text(9, 103, "Flat edge to G5. Other leg to GND.", 3);
    display_text(9, 116, ui.diode == DIODE_REVERSED ? "Separate the legs or turn it over." :
                                                   "Aim between diode and LED at 5 cm.", 3);
}

static void show_game(void)
{
    if (!ui.save_failed) {
        display_game(game_frame);
        return;
    }
    display_fill(0);
    display_rect(0, 0, SCREEN_W, 16, 3);
    display_text(9, 4, "Connect", 0);
    display_text(9, 31, "Could not save on this Stick.", 3);
    display_text(9, 53, "Check the save in Desktop", 3);
    display_text(9, 67, "before trying again.", 3);
}

static void draw_page(void)
{
    if (ui.view == VIEW_DIODE) {
        diode();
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

void ui_save_failed(void)
{
    ui.save_failed = true;
}

void pw_host_present(const uint8_t pixels[PW_SCREEN_PIXELS])
{
    memcpy(game_frame, pixels, sizeof(game_frame));
    if (ui.save_failed && !pw_showing_ir_result()) {
        ui.save_failed = false;
        display_fill(0);
    }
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
    ui.save_failed = false;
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
    uint64_t deadline = check_diode(now);
    if (ui.view != VIEW_PLAY) {
        if (ui.redraw || now >= ui.next_page) {
            draw_page();
            ui.next_page = now + 1000000;
            ui.redraw = false;
        }
        if (ui.next_page < deadline) deadline = ui.next_page;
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
