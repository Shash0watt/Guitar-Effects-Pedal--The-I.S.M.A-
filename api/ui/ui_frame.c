// Draws the current screen and routes input to it. No hardware here: ui.c
// calls these on the pedal.
#include "ui_frame.h"

#include "gfx.h"
#include "kit.h"
#include "screens/screens.h"

typedef struct {
    void (*draw)(void);
    void (*input)(const pb_event_t *event);
} screen_functions_t;

static const screen_functions_t SCREENS[SCREEN_COUNT] = {
    [SCREEN_HOME]     = { screen_home_draw,     screen_home_input },
    [SCREEN_MENU]     = { screen_menu_draw,     screen_menu_input },
    [SCREEN_PRESETS]  = { screen_presets_draw,  screen_presets_input },
    [SCREEN_BOARD]    = { screen_board_draw,    screen_board_input },
    [SCREEN_TUNER]    = { screen_tuner_draw,    screen_tuner_input },
    [SCREEN_LOOPER]   = { screen_looper_draw,   screen_looper_input },
    [SCREEN_SETTINGS] = { screen_settings_draw, screen_settings_input },
    [SCREEN_SYSTEM]   = { screen_system_draw,   screen_system_input },
    [SCREEN_EQ]       = { screen_eq_draw,       screen_eq_input },
};

uint32_t ui_render_frame(void)
{
    if (kit_update_theme()) { gfx_invalidate(); }
    gfx_begin_frame();
    gfx_rect(0, 0, GFX_WIDTH, GFX_HEIGHT, COLOR_BACKGROUND);
    if (pb.screen < SCREEN_COUNT) { SCREENS[pb.screen].draw(); }
    kit_draw_confetti();
    return gfx_finish_frame();
}

void ui_handle_event(const pb_event_t *event)
{
    if (pb_handle_global_input(event)) { return; }
    if (pb.screen < SCREEN_COUNT) { SCREENS[pb.screen].input(event); }
}
