#ifndef PHONE_CONTROL_INPUT_H
#define PHONE_CONTROL_INPUT_H

#include "audio.h"
#include "net.h"
#include <SDL2/SDL.h>
#include <stdbool.h>

typedef struct {
    bool left_down;
    bool pinch_active;
    bool screen_off;
    bool fullscreen;
    bool reset_window_requested;
} pc_input_state_t;

void pc_input_handle_event(pc_input_state_t *st, pc_conn_t *conn, pc_audio_t *audio,
                           SDL_Window *win, const SDL_Rect *dst_rect,
                           int video_w, int video_h, const SDL_Event *ev);

#endif
