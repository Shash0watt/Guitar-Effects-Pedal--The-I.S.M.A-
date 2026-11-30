#ifndef UI_FRAME_H
#define UI_FRAME_H

#include <stdint.h>

#include "../pedalboard/pedalboard.h"

// Draws the current screen and sends what changed. Returns the pixels sent.
uint32_t ui_render_frame(void);

// One input event: the controls that work everywhere first, then the screen.
void ui_handle_event(const pb_event_t *event);

#endif /* UI_FRAME_H */
