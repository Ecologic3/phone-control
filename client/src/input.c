#include "input.h"
#include "protocol.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Android KeyEvent keycodes
enum {
    AKEYCODE_HOME = 3,
    AKEYCODE_BACK = 4,
    AKEYCODE_0 = 7,
    AKEYCODE_DPAD_UP = 19,
    AKEYCODE_DPAD_DOWN = 20,
    AKEYCODE_DPAD_LEFT = 21,
    AKEYCODE_DPAD_RIGHT = 22,
    AKEYCODE_POWER = 26,
    AKEYCODE_A = 29,
    AKEYCODE_COMMA = 55,
    AKEYCODE_PERIOD = 56,
    AKEYCODE_TAB = 61,
    AKEYCODE_SPACE = 62,
    AKEYCODE_ENTER = 66,
    AKEYCODE_DEL = 67,
    AKEYCODE_GRAVE = 68,
    AKEYCODE_MINUS = 69,
    AKEYCODE_EQUALS = 70,
    AKEYCODE_LEFT_BRACKET = 71,
    AKEYCODE_RIGHT_BRACKET = 72,
    AKEYCODE_BACKSLASH = 73,
    AKEYCODE_SEMICOLON = 74,
    AKEYCODE_APOSTROPHE = 75,
    AKEYCODE_SLASH = 76,
    AKEYCODE_PAGE_UP = 92,
    AKEYCODE_PAGE_DOWN = 93,
    AKEYCODE_ESCAPE = 111,
    AKEYCODE_FORWARD_DEL = 112,
    AKEYCODE_MOVE_HOME = 122,
    AKEYCODE_MOVE_END = 123,
    AKEYCODE_INSERT = 124,
    AKEYCODE_APP_SWITCH = 187,
    AKEYCODE_WAKEUP = 224
};

// Android KeyEvent metastates
enum {
    AMETA_ALT_ON = 0x02,
    AMETA_ALT_LEFT_ON = 0x10,
    AMETA_SHIFT_ON = 0x01,
    AMETA_SHIFT_LEFT_ON = 0x40,
    AMETA_CTRL_ON = 0x1000,
    AMETA_CTRL_LEFT_ON = 0x2000,
    AMETA_META_ON = 0x10000,
    AMETA_META_LEFT_ON = 0x20000
};

static void send_touch(pc_conn_t *conn, uint8_t action, uint8_t pointer_id,
                       int x, int y, int w, int h, uint16_t pressure) {
    uint8_t p[12];
    p[0] = action;
    p[1] = pointer_id;
    put_u16_be(p + 2, (uint16_t)x);
    put_u16_be(p + 4, (uint16_t)y);
    put_u16_be(p + 6, (uint16_t)w);
    put_u16_be(p + 8, (uint16_t)h);
    put_u16_be(p + 10, pressure);
    pc_conn_send(conn, CMD_TOUCH, p, sizeof(p));
}

static void send_key(pc_conn_t *conn, uint8_t action, uint32_t keycode, uint16_t repeat, uint32_t meta) {
    uint8_t p[11];
    p[0] = action;
    put_u32_be(p + 1, keycode);
    put_u16_be(p + 5, repeat);
    put_u32_be(p + 7, meta);
    pc_conn_send(conn, CMD_KEY, p, sizeof(p));
}

static void send_key_click(pc_conn_t *conn, uint32_t keycode) {
    send_key(conn, AKEY_ACTION_DOWN, keycode, 0, 0);
    send_key(conn, AKEY_ACTION_UP, keycode, 0, 0);
}

static void send_action(pc_conn_t *conn, uint8_t act) {
    pc_conn_send(conn, CMD_ACTION, &act, 1);
}

static bool map_window_to_video(const SDL_Rect *dst, int vw, int vh,
                                int mx, int my, bool clamp, int *out_x, int *out_y) {
    if (dst->w <= 0 || dst->h <= 0 || vw <= 0 || vh <= 0) return false;
    if (!clamp) {
        if (mx < dst->x || mx >= dst->x + dst->w || my < dst->y || my >= dst->y + dst->h) {
            return false;
        }
    }
    double rx = (double)(mx - dst->x) / (double)dst->w;
    double ry = (double)(my - dst->y) / (double)dst->h;
    if (rx < 0.0) rx = 0.0;
    if (rx > 1.0) rx = 1.0;
    if (ry < 0.0) ry = 0.0;
    if (ry > 1.0) ry = 1.0;
    int x = (int)llround(rx * (vw - 1));
    int y = (int)llround(ry * (vh - 1));
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= vw) x = vw - 1;
    if (y >= vh) y = vh - 1;
    *out_x = x;
    *out_y = y;
    return true;
}

static uint32_t sdl_mod_to_android(Uint16 mod) {
    uint32_t m = 0;
    if (mod & KMOD_SHIFT) m |= AMETA_SHIFT_ON | AMETA_SHIFT_LEFT_ON;
    if (mod & KMOD_CTRL)  m |= AMETA_CTRL_ON | AMETA_CTRL_LEFT_ON;
    if (mod & KMOD_ALT)   m |= AMETA_ALT_ON | AMETA_ALT_LEFT_ON;
    if (mod & KMOD_GUI)   m |= AMETA_META_ON | AMETA_META_LEFT_ON;
    return m;
}

static int sdl_key_to_android(SDL_Keycode sym) {
    if (sym >= SDLK_a && sym <= SDLK_z) return AKEYCODE_A + (sym - SDLK_a);
    if (sym >= SDLK_0 && sym <= SDLK_9) return AKEYCODE_0 + (sym - SDLK_0);
    if (sym >= SDLK_KP_1 && sym <= SDLK_KP_9) return AKEYCODE_0 + 1 + (sym - SDLK_KP_1);
    if (sym == SDLK_KP_0) return AKEYCODE_0;
    switch (sym) {
        case SDLK_RETURN:
        case SDLK_KP_ENTER: return AKEYCODE_ENTER;
        case SDLK_BACKSPACE: return AKEYCODE_DEL;
        case SDLK_DELETE: return AKEYCODE_FORWARD_DEL;
        case SDLK_TAB: return AKEYCODE_TAB;
        case SDLK_SPACE: return AKEYCODE_SPACE;
        case SDLK_ESCAPE: return AKEYCODE_BACK;
        case SDLK_UP: return AKEYCODE_DPAD_UP;
        case SDLK_DOWN: return AKEYCODE_DPAD_DOWN;
        case SDLK_LEFT: return AKEYCODE_DPAD_LEFT;
        case SDLK_RIGHT: return AKEYCODE_DPAD_RIGHT;
        case SDLK_HOME: return AKEYCODE_MOVE_HOME;
        case SDLK_END: return AKEYCODE_MOVE_END;
        case SDLK_PAGEUP: return AKEYCODE_PAGE_UP;
        case SDLK_PAGEDOWN: return AKEYCODE_PAGE_DOWN;
        case SDLK_INSERT: return AKEYCODE_INSERT;
        case SDLK_COMMA: return AKEYCODE_COMMA;
        case SDLK_PERIOD: return AKEYCODE_PERIOD;
        case SDLK_MINUS: return AKEYCODE_MINUS;
        case SDLK_EQUALS: return AKEYCODE_EQUALS;
        case SDLK_LEFTBRACKET: return AKEYCODE_LEFT_BRACKET;
        case SDLK_RIGHTBRACKET: return AKEYCODE_RIGHT_BRACKET;
        case SDLK_BACKSLASH: return AKEYCODE_BACKSLASH;
        case SDLK_SEMICOLON: return AKEYCODE_SEMICOLON;
        case SDLK_QUOTE: return AKEYCODE_APOSTROPHE;
        case SDLK_SLASH: return AKEYCODE_SLASH;
        case SDLK_BACKQUOTE: return AKEYCODE_GRAVE;
        default: return 0;
    }
}

static bool is_printable_sdl_key(SDL_Keycode sym) {
    return (sym >= 0x20 && sym <= 0x7E);
}

static void push_clipboard_and_paste(pc_conn_t *conn) {
    char *clip = SDL_GetClipboardText();
    if (!clip) return;
    size_t len = strlen(clip);
    if (len > 0 && len < 256 * 1024) {
        uint8_t *buf = malloc(1 + len);
        if (buf) {
            buf[0] = 1; // set + paste
            memcpy(buf + 1, clip, len);
            pc_conn_send(conn, CMD_SET_CLIPBOARD, buf, (uint32_t)(1 + len));
            free(buf);
        }
    }
    SDL_free(clip);
}

void pc_input_handle_event(pc_input_state_t *st, pc_conn_t *conn, pc_audio_t *audio,
                           SDL_Window *win, const SDL_Rect *dst_rect,
                           int video_w, int video_h, const SDL_Event *ev) {
    switch (ev->type) {
        case SDL_MOUSEBUTTONDOWN: {
            if (ev->button.button == SDL_BUTTON_LEFT) {
                int x, y;
                if (map_window_to_video(dst_rect, video_w, video_h, ev->button.x, ev->button.y, false, &x, &y)) {
                    st->left_down = true;
                    SDL_CaptureMouse(SDL_TRUE);
                    send_touch(conn, AMOTION_ACTION_DOWN, 0, x, y, video_w, video_h, 65535);
                    if (SDL_GetModState() & KMOD_CTRL) {
                        st->pinch_active = true;
                        int mx = video_w - 1 - x;
                        int my = video_h - 1 - y;
                        send_touch(conn, AMOTION_ACTION_POINTER_DOWN, 1, mx, my, video_w, video_h, 65535);
                    }
                }
            } else if (ev->button.button == SDL_BUTTON_RIGHT) {
                send_key_click(conn, AKEYCODE_BACK);
            } else if (ev->button.button == SDL_BUTTON_MIDDLE) {
                send_key_click(conn, AKEYCODE_HOME);
            } else if (ev->button.button == SDL_BUTTON_X1) {
                send_key_click(conn, AKEYCODE_BACK);
            } else if (ev->button.button == SDL_BUTTON_X2) {
                send_key_click(conn, AKEYCODE_APP_SWITCH);
            }
            break;
        }

        case SDL_MOUSEMOTION: {
            if (st->left_down) {
                int x, y;
                if (map_window_to_video(dst_rect, video_w, video_h, ev->motion.x, ev->motion.y, true, &x, &y)) {
                    send_touch(conn, AMOTION_ACTION_MOVE, 0, x, y, video_w, video_h, 65535);
                    if (st->pinch_active) {
                        int mx = video_w - 1 - x;
                        int my = video_h - 1 - y;
                        send_touch(conn, AMOTION_ACTION_MOVE, 1, mx, my, video_w, video_h, 65535);
                    }
                }
            }
            break;
        }

        case SDL_MOUSEBUTTONUP: {
            if (ev->button.button == SDL_BUTTON_LEFT && st->left_down) {
                int x, y;
                map_window_to_video(dst_rect, video_w, video_h, ev->button.x, ev->button.y, true, &x, &y);
                if (st->pinch_active) {
                    int mx = video_w - 1 - x;
                    int my = video_h - 1 - y;
                    send_touch(conn, AMOTION_ACTION_POINTER_UP, 1, mx, my, video_w, video_h, 0);
                    st->pinch_active = false;
                }
                send_touch(conn, AMOTION_ACTION_UP, 0, x, y, video_w, video_h, 0);
                st->left_down = false;
                SDL_CaptureMouse(SDL_FALSE);
            }
            break;
        }

        case SDL_MOUSEWHEEL: {
            int mx, my;
            SDL_GetMouseState(&mx, &my);
            int x, y;
            if (map_window_to_video(dst_rect, video_w, video_h, mx, my, false, &x, &y)) {
                float hx = ev->wheel.preciseX;
                float vy = ev->wheel.preciseY;
                if (ev->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
                    hx = -hx;
                    vy = -vy;
                }
                int16_t hs = (int16_t)(hx * 100.0f);
                int16_t vs = (int16_t)(vy * 100.0f);
                uint8_t p[12];
                put_u16_be(p + 0, (uint16_t)x);
                put_u16_be(p + 2, (uint16_t)y);
                put_u16_be(p + 4, (uint16_t)video_w);
                put_u16_be(p + 6, (uint16_t)video_h);
                put_u16_be(p + 8, (uint16_t)hs);
                put_u16_be(p + 10, (uint16_t)vs);
                pc_conn_send(conn, CMD_SCROLL, p, sizeof(p));
            }
            break;
        }

        case SDL_TEXTINPUT: {
            Uint16 mod = SDL_GetModState();
            if (!(mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI))) {
                size_t len = strlen(ev->text.text);
                if (len > 0) {
                    pc_conn_send(conn, CMD_TEXT, ev->text.text, (uint32_t)len);
                }
            }
            break;
        }

        case SDL_KEYDOWN:
        case SDL_KEYUP: {
            bool down = (ev->type == SDL_KEYDOWN);
            SDL_Keycode sym = ev->key.keysym.sym;
            Uint16 mod = ev->key.keysym.mod;

            // Alt+* host shortcuts (handled on keydown only)
            if (mod & KMOD_ALT) {
                if (!down || ev->key.repeat) break;
                switch (sym) {
                    case SDLK_h: send_key_click(conn, AKEYCODE_HOME); break;
                    case SDLK_b: send_key_click(conn, AKEYCODE_BACK); break;
                    case SDLK_s: send_key_click(conn, AKEYCODE_APP_SWITCH); break;
                    case SDLK_p: send_key_click(conn, AKEYCODE_POWER); break;
                    case SDLK_n:
                        send_action(conn, (mod & KMOD_SHIFT) ? ACT_COLLAPSE_PANELS : ACT_EXPAND_NOTIFICATIONS);
                        break;
                    case SDLK_o: {
                        st->screen_off = !st->screen_off;
                        uint8_t mode = st->screen_off ? 0 : 1;
                        pc_conn_send(conn, CMD_SET_SCREEN_POWER, &mode, 1);
                        break;
                    }
                    case SDLK_m:
                        if (audio) pc_audio_set_muted(audio, !pc_audio_is_muted(audio));
                        break;
                    case SDLK_f:
                        st->fullscreen = !st->fullscreen;
                        SDL_SetWindowFullscreen(win, st->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                        break;
                    case SDLK_r:
                        st->reset_window_requested = true;
                        break;
                    case SDLK_v:
                        push_clipboard_and_paste(conn);
                        break;
                    case SDLK_k:
                        send_action(conn, ACT_REQUEST_KEYFRAME);
                        break;
                    case SDLK_UP:
                        pc_audio_set_volume(audio, pc_audio_get_volume(audio) + PC_AUDIO_VOLUME_STEP);
                        break;
                    case SDLK_DOWN:
                        pc_audio_set_volume(audio, pc_audio_get_volume(audio) - PC_AUDIO_VOLUME_STEP);
                        break;
                    default: break;
                }
                break;
            }

            // Ctrl+V seamlessly syncs PC clipboard and pastes on phone
            if ((mod & KMOD_CTRL) && sym == SDLK_v) {
                if (down && !ev->key.repeat) {
                    push_clipboard_and_paste(conn);
                }
                break;
            }

            // Skip plain printable keys when no Ctrl/Meta is held (SDL_TEXTINPUT handles them with full UTF-8/layout)
            if (!(mod & (KMOD_CTRL | KMOD_GUI)) && is_printable_sdl_key(sym)) {
                break;
            }

            int akey = sdl_key_to_android(sym);
            if (akey != 0) {
                uint32_t ameta = sdl_mod_to_android(mod);
                send_key(conn, down ? AKEY_ACTION_DOWN : AKEY_ACTION_UP,
                         (uint32_t)akey, ev->key.repeat ? 1 : 0, ameta);
            }
            break;
        }

        default:
            break;
    }
}
