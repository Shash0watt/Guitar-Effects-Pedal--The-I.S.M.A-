#ifndef SCREENS_H
#define SCREENS_H

// One file per screen, each a port of the prototype's screens/<name>.js.
// draw(): draws the whole frame with gfx_* and kit_* (pure: reads pb, changes nothing).
// input(): handles the encoder events the global controls didn't use; changes
// the pedal only through pb_* actions (the pb.cursor fields are the screen's own).

#include "../../pedalboard/pedalboard.h"

void screen_home_draw(void);      void screen_home_input(const pb_event_t *event);
void screen_menu_draw(void);      void screen_menu_input(const pb_event_t *event);
void screen_presets_draw(void);   void screen_presets_input(const pb_event_t *event);
void screen_board_draw(void);     void screen_board_input(const pb_event_t *event);
void screen_tuner_draw(void);     void screen_tuner_input(const pb_event_t *event);
void screen_looper_draw(void);    void screen_looper_input(const pb_event_t *event);
void screen_settings_draw(void);  void screen_settings_input(const pb_event_t *event);
void screen_system_draw(void);    void screen_system_input(const pb_event_t *event);
void screen_eq_draw(void);        void screen_eq_input(const pb_event_t *event);

#endif /* SCREENS_H */
