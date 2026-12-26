#define _POSIX_C_SOURCE 200809L
#include "audio.h"
#include "input.h"
#include "net.h"
#include "protocol.h"
#include "video.h"

#include <SDL2/SDL.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit = 0;

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

static bool try_exec_dialog(char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (pid < 0) return false;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) != 127;
}

static void show_error_dialog(const char *msg) {
    fprintf(stderr, "%s\n", msg);

    const char *drv = getenv("SDL_VIDEODRIVER");
    if (drv && strcmp(drv, "dummy") == 0) return;
    if (!getenv("WAYLAND_DISPLAY") && !getenv("DISPLAY")) return;

    char *kdialog_argv[] = { "kdialog", "--title", "Phone Control", "--icon", "phone-control", "--error", (char *)msg, NULL };
    if (try_exec_dialog(kdialog_argv)) return;

    char *zenity_argv[] = { "zenity", "--error", "--title=Phone Control", "--no-markup", "--text", (char *)msg, NULL };
    if (try_exec_dialog(zenity_argv)) return;

    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Phone Control", msg, NULL);
}

typedef struct {
    pc_conn_t *conn;
    pc_video_t *video;
    pc_audio_t *audio;
    uint32_t evt_video_cfg;
    uint32_t evt_clipboard;
    uint32_t evt_device_name;
    uint32_t evt_screen_state;
    uint32_t evt_disconnected;
    bool running;
    bool stats;
} recv_ctx_t;

static int recv_thread_fn(void *arg) {
    recv_ctx_t *rc = (recv_ctx_t *)arg;
    uint8_t *buf = NULL;
    size_t cap = 0;

    uint64_t stat_t0 = SDL_GetTicks64();
    uint64_t v_frames = 0, v_bytes = 0, a_pkts = 0, a_samples = 0, a_errs = 0;
    int cur_vw = 0, cur_vh = 0, cur_acodec = 0, a_peak = 0;

    while (rc->running && !g_quit) {
        uint8_t hdr[5];
        if (!pc_net_read_exact(rc->conn->fd, hdr, sizeof(hdr))) {
            break;
        }
        uint8_t type = hdr[0];
        uint32_t len = get_u32_be(hdr + 1);
        if (len > 16 * 1024 * 1024) {
            fprintf(stderr, "[net] invalid packet size %u\n", len);
            break;
        }
        if (len > cap) {
            uint8_t *nb = realloc(buf, len + 1);
            if (!nb) break;
            buf = nb;
            cap = len;
        }
        if (len > 0 && !pc_net_read_exact(rc->conn->fd, buf, len)) {
            break;
        }

        switch (type) {
            case MSG_VIDEO_CONFIG:
                if (len >= 6) {
                    int codec = buf[0];
                    int w = get_u16_be(buf + 1);
                    int h = get_u16_be(buf + 3);
                    cur_vw = w;
                    cur_vh = h;
                    pc_video_configure(rc->video, codec, w, h);
                    SDL_Event ev;
                    SDL_zero(ev);
                    ev.type = rc->evt_video_cfg;
                    ev.user.code = (w << 16) | (h & 0xFFFF);
                    SDL_PushEvent(&ev);
                }
                break;

            case MSG_VIDEO_PACKET:
                if (len > 9) {
                    uint64_t pts = get_u64_be(buf);
                    uint8_t flags = buf[8];
                    v_bytes += len - 9;
                    if (pc_video_decode_packet(rc->video, buf + 9, len - 9, pts, flags)) {
                        v_frames++;
                    }
                }
                break;

            case MSG_AUDIO_CONFIG:
                if (len >= 6) {
                    int codec = buf[0];
                    int sr = (int)get_u32_be(buf + 1);
                    int ch = buf[5];
                    cur_acodec = codec;
                    pc_audio_configure(rc->audio, codec, sr, ch);
                }
                break;

            case MSG_AUDIO_PACKET:
                if (len > 8) {
                    int peak = 0;
                    int s = pc_audio_push_packet(rc->audio, buf + 8, len - 8, &peak);
                    if (s > 0) {
                        a_pkts++;
                        a_samples += (uint64_t)s;
                        if (peak > a_peak) a_peak = peak;
                    } else if (s < 0) {
                        a_errs++;
                    }
                }
                break;

            case MSG_CLIPBOARD:
                if (len > 0) {
                    char *text = malloc(len + 1);
                    if (text) {
                        memcpy(text, buf, len);
                        text[len] = '\0';
                        SDL_Event ev;
                        SDL_zero(ev);
                        ev.type = rc->evt_clipboard;
                        ev.user.data1 = text;
                        SDL_PushEvent(&ev);
                    }
                }
                break;

            case MSG_DEVICE_INFO:
                if (len >= 1) {
                    uint8_t n = buf[0];
                    if (1u + n <= len) {
                        char *name = malloc((size_t)n + 1);
                        if (name) {
                            memcpy(name, buf + 1, n);
                            name[n] = '\0';
                            SDL_Event ev;
                            SDL_zero(ev);
                            ev.type = rc->evt_device_name;
                            ev.user.data1 = name;
                            SDL_PushEvent(&ev);
                        }
                    }
                }
                break;

            case MSG_SCREEN_STATE:
                if (len >= 1) {
                    SDL_Event ev;
                    SDL_zero(ev);
                    ev.type = rc->evt_screen_state;
                    ev.user.code = (buf[0] == 0) ? 1 : 0; // 1 = screen off, 0 = screen on
                    SDL_PushEvent(&ev);
                }
                break;

            default:
                break;
        }

        if (rc->stats) {
            uint64_t now = SDL_GetTicks64();
            if (now - stat_t0 >= 1000) {
                double dt = (double)(now - stat_t0) / 1000.0;
                fprintf(stderr, "[stats] video %dx%d %.1f fps (%.2f Mbps) | audio codec=%d %.0f pkt/s %.0f smp/s peak=%d errs=%llu\n",
                        cur_vw, cur_vh, v_frames / dt, (v_bytes * 8.0) / (dt * 1e6),
                        cur_acodec, a_pkts / dt, a_samples / dt, a_peak, (unsigned long long)a_errs);
                stat_t0 = now;
                v_frames = v_bytes = a_pkts = a_samples = a_errs = 0;
                a_peak = 0;
            }
        }
    }

    free(buf);
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = rc->evt_disconnected;
    SDL_PushEvent(&ev);
    return 0;
}

static void compute_fit_window(int vw, int vh, int *out_w, int *out_h) {
    SDL_Rect bounds = { 0, 0, 1920, 1080 };
    SDL_GetDisplayUsableBounds(0, &bounds);
    int max_w = (int)(bounds.w * 0.85);
    int max_h = (int)(bounds.h * 0.88);
    if (max_w < 320) max_w = 320;
    if (max_h < 320) max_h = 320;

    double scale = 1.0;
    if (vw > max_w) scale = (double)max_w / vw;
    if (vh * scale > max_h) scale = (double)max_h / vh;
    *out_w = (int)(vw * scale);
    *out_h = (int)(vh * scale);
}

static SDL_Rect compute_dst_rect(int win_w, int win_h, int vw, int vh) {
    SDL_Rect r = { 0, 0, win_w, win_h };
    if (vw <= 0 || vh <= 0 || win_w <= 0 || win_h <= 0) return r;
    double win_aspect = (double)win_w / win_h;
    double vid_aspect = (double)vw / vh;
    if (win_aspect > vid_aspect) {
        r.h = win_h;
        r.w = (int)(win_h * vid_aspect + 0.5);
        r.x = (win_w - r.w) / 2;
        r.y = 0;
    } else {
        r.w = win_w;
        r.h = (int)(win_w / vid_aspect + 0.5);
        r.x = 0;
        r.y = (win_h - r.h) / 2;
    }
    return r;
}

static void print_usage(const char *prog) {
    printf(
        "Usage: %s [options] [host]\n\n"
        "Connection:\n"
        "  -H, --host <ip>        Connect directly to persistent daemon (no ADB needed)\n"
        "  -p, --port <port>      Daemon TCP port (default: %d)\n"
        "  -s, --serial <serial>  ADB device serial\n"
        "      --daemon-start     Bootstrap persistent wireless daemon on phone via ADB\n"
        "      --daemon-stop      Stop persistent wireless daemon\n\n"
        "Stream quality:\n"
        "  -f, --fps <n>          Target FPS (default: 120)\n"
        "  -b, --bitrate <mbps>   Video bitrate in Mbps (default: 16)\n"
        "  -m, --max-size <px>    Max dimension, 0 = native (default: 0)\n"
        "      --hevc             Use HEVC (H.265) instead of H.264\n"
        "      --no-audio         Disable phone audio forwarding\n"
        "      --pcm-audio        Send uncompressed 48kHz stereo PCM instead of Opus\n"
        "  -S, --turn-screen-off  Turn phone screen off once unlocked (default)\n"
        "      --keep-screen-on   Keep physical phone screen on while mirroring\n"
        "      --borderless       Launch borderless window\n"
        "      --always-on-top    Keep window above other windows\n"
        "      --stats            Print live FPS/bitrate/audio stats to stderr\n"
        "  -h, --help             Show this help\n\n"
        "Shortcuts:\n"
        "  Left click/drag   Touch / swipe        Ctrl+Left drag    Pinch to zoom\n"
        "  Right click       Back                 Middle click      Home\n"
        "  Mouse X1/X2       Back / Recents       Scroll wheel      Scroll\n"
        "  Ctrl+V            Sync clipboard+paste Alt+O             Toggle phone screen off\n"
        "  Alt+H/B/S/N/P     Home/Back/Recents/Notifications/Power\n"
        "  Alt+M             Mute audio           Alt+F             Fullscreen\n"
        "  Alt+Up/Down       Desktop volume       Alt+R             Reset window fit\n",
        prog, PC_DEFAULT_PORT);
}

int main(int argc, char **argv) {
    const char *host = NULL;
    const char *serial = NULL;
    int port = PC_DEFAULT_PORT;
    bool daemon_start = false;
    bool daemon_stop = false;
    bool borderless = false;
    bool always_on_top = false;
    bool show_stats = false;

    pc_session_cfg_t cfg = {
        .max_size = 0,
        .bitrate = 16000000,
        .fps = 120,
        .video_codec = PC_VCODEC_H264,
        .audio_mode = PC_AUDIO_OPUS,
        .flags = 1 // smart screen-off once unlocked by default
    };

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            print_usage(argv[0]);
            return 0;
        } else if ((!strcmp(argv[i], "-H") || !strcmp(argv[i], "--host")) && i + 1 < argc) {
            host = argv[++i];
        } else if ((!strcmp(argv[i], "-p") || !strcmp(argv[i], "--port")) && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if ((!strcmp(argv[i], "-s") || !strcmp(argv[i], "--serial")) && i + 1 < argc) {
            serial = argv[++i];
        } else if ((!strcmp(argv[i], "-f") || !strcmp(argv[i], "--fps")) && i + 1 < argc) {
            cfg.fps = (uint16_t)atoi(argv[++i]);
        } else if ((!strcmp(argv[i], "-b") || !strcmp(argv[i], "--bitrate")) && i + 1 < argc) {
            double mbps = atof(argv[++i]);
            if (mbps > 0.5) cfg.bitrate = (uint32_t)(mbps * 1000000.0);
        } else if ((!strcmp(argv[i], "-m") || !strcmp(argv[i], "--max-size")) && i + 1 < argc) {
            cfg.max_size = (uint32_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--hevc")) {
            cfg.video_codec = PC_VCODEC_HEVC;
        } else if (!strcmp(argv[i], "--no-audio")) {
            cfg.audio_mode = PC_AUDIO_OFF;
        } else if (!strcmp(argv[i], "--pcm-audio")) {
            cfg.audio_mode = PC_AUDIO_PCM16;
        } else if (!strcmp(argv[i], "-S") || !strcmp(argv[i], "--screen-off") || !strcmp(argv[i], "--turn-screen-off")) {
            cfg.flags |= 1;
        } else if (!strcmp(argv[i], "--keep-screen-on")) {
            cfg.flags &= ~1u;
        } else if (!strcmp(argv[i], "--borderless")) {
            borderless = true;
        } else if (!strcmp(argv[i], "--always-on-top")) {
            always_on_top = true;
        } else if (!strcmp(argv[i], "--stats")) {
            show_stats = true;
        } else if (!strcmp(argv[i], "--daemon-start")) {
            daemon_start = true;
        } else if (!strcmp(argv[i], "--daemon-stop")) {
            daemon_stop = true;
        } else if (argv[i][0] != '-' && !host) {
            host = argv[i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (daemon_stop) {
        return pc_daemon_stop(host, port, serial) ? 0 : 1;
    }

    char dex_path[600] = {0};
    if (daemon_start) {
        char adb_serial[128];
        if (!pc_adb_find_device(serial, adb_serial, sizeof(adb_serial))) {
            fprintf(stderr, "No ADB device connected to bootstrap daemon.\n");
            return 1;
        }
        if (!pc_find_dex_path(dex_path, sizeof(dex_path))) {
            fprintf(stderr, "phone-control-server.dex not found. Run `make` first.\n");
            return 1;
        }
        char detected_host[128] = {0};
        return pc_daemon_start(adb_serial, dex_path, port, detected_host, sizeof(detected_host)) ? 0 : 1;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    // Connect: explicit --host -> TCP daemon; else try ADB USB/wireless -> fallback to saved daemon host
    pc_conn_t conn;
    bool connected = false;
    char saved_host[128] = {0};
    char token[128] = {0};

    if (host) {
        pc_load_or_create_token(token, sizeof(token), false);
        if (pc_conn_open_tcp(&conn, host, port, token, &cfg)) {
            pc_save_last_host(host);
            connected = true;
        } else {
            char err[256];
            snprintf(err, sizeof(err), "Could not connect to %s:%d.", host, port);
            show_error_dialog(err);
            return 1;
        }
    } else {
        char adb_serial[128];
        bool adb_attempted = false;
        if (pc_adb_find_device(serial, adb_serial, sizeof(adb_serial))) {
            adb_attempted = true;
            if (!pc_find_dex_path(dex_path, sizeof(dex_path))) {
                show_error_dialog("phone-control-server.dex not found.");
                return 1;
            }
            if (pc_conn_open_adb(&conn, adb_serial, dex_path, &cfg)) {
                connected = true;
            }
        }
        if (!connected && pc_load_last_host(saved_host, sizeof(saved_host)) &&
            pc_load_or_create_token(token, sizeof(token), false)) {
            fprintf(stderr, "No ADB device found; trying wireless daemon at %s:%d...\n", saved_host, port);
            if (pc_conn_open_tcp(&conn, saved_host, port, token, &cfg)) {
                connected = true;
            }
        }
        if (!connected) {
            if (adb_attempted) {
                char err[256];
                snprintf(err, sizeof(err), "Failed to connect to ADB device %s.", adb_serial);
                show_error_dialog(err);
            } else if (saved_host[0]) {
                char err[256];
                snprintf(err, sizeof(err), "No ADB device found, and wireless daemon at %s:%d is unreachable.", saved_host, port);
                show_error_dialog(err);
            } else {
                show_error_dialog("No ADB device connected.");
            }
            return 1;
        }
    }

    SDL_SetHint(SDL_HINT_APP_NAME, "phone-control");
    SDL_SetHint("SDL_APP_ID", "phone-control");
    SDL_SetHint("SDL_VIDEO_WAYLAND_WMCLASS", "phone-control");
    SDL_SetHint("SDL_VIDEO_X11_WMCLASS", "phone-control");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "2");
    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "0");
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        pc_conn_close(&conn);
        return 1;
    }

    uint32_t evt_base = SDL_RegisterEvents(6);
    uint32_t evt_new_frame    = evt_base + 0;
    uint32_t evt_video_cfg    = evt_base + 1;
    uint32_t evt_clipboard    = evt_base + 2;
    uint32_t evt_device_name  = evt_base + 3;
    uint32_t evt_screen_state = evt_base + 4;
    uint32_t evt_disconnected = evt_base + 5;

    Uint32 win_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_MAXIMIZED;
    if (borderless) win_flags |= SDL_WINDOW_BORDERLESS;
    if (always_on_top) win_flags |= SDL_WINDOW_ALWAYS_ON_TOP;

    SDL_Window *win = SDL_CreateWindow("phone-control",
                                       SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       440, 960, win_flags);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        pc_conn_close(&conn);
        SDL_Quit();
        return 1;
    }

    SDL_Renderer *renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!renderer) {
        renderer = SDL_CreateRenderer(win, -1, 0);
    }

    pc_video_t *video = pc_video_create(evt_new_frame);
    pc_audio_t *audio = pc_audio_create();
    int saved_volume = 0;
    if (pc_load_volume(&saved_volume)) pc_audio_set_volume(audio, saved_volume);

    recv_ctx_t rc = {
        .conn = &conn,
        .video = video,
        .audio = audio,
        .evt_video_cfg = evt_video_cfg,
        .evt_clipboard = evt_clipboard,
        .evt_device_name = evt_device_name,
        .evt_screen_state = evt_screen_state,
        .evt_disconnected = evt_disconnected,
        .running = true,
        .stats = show_stats
    };
    SDL_Thread *recv_thread = SDL_CreateThread(recv_thread_fn, "pc-recv", &rc);

    SDL_StartTextInput();

    SDL_Texture *tex = NULL;
    int video_w = 0, video_h = 0;
    uint64_t last_seq = 0;
    bool need_render = true;
    bool disconnected_unexpectedly = false;
    char dev_name[128] = "phone-control";
    bool prev_muted = false;
    int prev_volume = pc_audio_get_volume(audio);
    pc_input_state_t input_state = {0};
    input_state.screen_off = false; // updated live by server MSG_SCREEN_STATE
    bool prev_screen_off = false;

    while (!g_quit) {
        SDL_Event ev;
        if (!SDL_WaitEventTimeout(&ev, 100)) {
            continue;
        }

        do {
            if (ev.type == SDL_QUIT) {
                g_quit = 1;
            } else if (ev.type == evt_disconnected) {
                if (!g_quit) disconnected_unexpectedly = true;
                g_quit = 1;
            } else if (ev.type == evt_new_frame) {
                need_render = true;
            } else if (ev.type == evt_video_cfg) {
                int w = (ev.user.code >> 16) & 0xFFFF;
                int h = ev.user.code & 0xFFFF;
                if (w > 0 && h > 0) {
                    video_w = w;
                    video_h = h;
                    Uint32 cur_flags = SDL_GetWindowFlags(win);
                    if (!input_state.fullscreen && !(cur_flags & SDL_WINDOW_MAXIMIZED)) {
                        int fw, fh;
                        compute_fit_window(w, h, &fw, &fh);
                        SDL_SetWindowSize(win, fw, fh);
                    }
                    need_render = true;
                }
            } else if (ev.type == evt_clipboard) {
                char *text = (char *)ev.user.data1;
                if (text) {
                    SDL_SetClipboardText(text);
                    free(text);
                }
            } else if (ev.type == evt_device_name) {
                char *name = (char *)ev.user.data1;
                if (name) {
                    snprintf(dev_name, sizeof(dev_name), "%s", name);
                    char title[192];
                    snprintf(title, sizeof(title), "%s%s%s", dev_name,
                             prev_muted ? " [muted]" : "",
                             input_state.screen_off ? " [screen off]" : "");
                    SDL_SetWindowTitle(win, title);
                    free(name);
                }
            } else if (ev.type == evt_screen_state) {
                input_state.screen_off = (ev.user.code != 0);
                if (input_state.screen_off != prev_screen_off) {
                    prev_screen_off = input_state.screen_off;
                    char title[192];
                    snprintf(title, sizeof(title), "%s [volume %d%%]%s%s", dev_name, prev_volume,
                             prev_muted ? " [muted]" : "",
                             input_state.screen_off ? " [screen off]" : "");
                    SDL_SetWindowTitle(win, title);
                }
            } else {
                if (ev.type == SDL_WINDOWEVENT) {
                    if (ev.window.event == SDL_WINDOWEVENT_EXPOSED ||
                        ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                        ev.window.event == SDL_WINDOWEVENT_RESIZED) {
                        need_render = true;
                    }
                }
                int win_w = 0, win_h = 0;
                SDL_GetWindowSize(win, &win_w, &win_h);
                SDL_Rect dst_win = compute_dst_rect(win_w, win_h, video_w, video_h);
                pc_input_handle_event(&input_state, &conn, audio, win, &dst_win, video_w, video_h, &ev);
                if (input_state.reset_window_requested && video_w > 0 && video_h > 0) {
                    input_state.reset_window_requested = false;
                    SDL_RestoreWindow(win);
                    int fw, fh;
                    compute_fit_window(video_w, video_h, &fw, &fh);
                    SDL_SetWindowSize(win, fw, fh);
                    need_render = true;
                }
                bool cur_muted = pc_audio_is_muted(audio);
                int cur_volume = pc_audio_get_volume(audio);
                if (cur_muted != prev_muted || cur_volume != prev_volume || input_state.screen_off != prev_screen_off) {
                    if (cur_volume != prev_volume) pc_save_volume(cur_volume);
                    prev_muted = cur_muted;
                    prev_volume = cur_volume;
                    prev_screen_off = input_state.screen_off;
                    char title[192];
                    snprintf(title, sizeof(title), "%s [volume %d%%]%s%s", dev_name, cur_volume,
                             cur_muted ? " [muted]" : "",
                             input_state.screen_off ? " [screen off]" : "");
                    SDL_SetWindowTitle(win, title);
                }
            }
        } while (!g_quit && SDL_PollEvent(&ev));

        if (need_render && !g_quit) {
            need_render = false;
            int uw = video_w, uh = video_h;
            pc_video_upload_latest(video, renderer, &tex, &uw, &uh, &last_seq);
            if (uw > 0 && uh > 0) {
                video_w = uw;
                video_h = uh;
            }

            int rw = 0, rh = 0;
            SDL_GetRendererOutputSize(renderer, &rw, &rh);
            SDL_Rect dst = compute_dst_rect(rw, rh, video_w, video_h);

            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            if (tex) {
                SDL_RenderCopy(renderer, tex, NULL, &dst);
            }
            SDL_RenderPresent(renderer);
        }
    }

    rc.running = false;
    pc_conn_close(&conn);
    SDL_WaitThread(recv_thread, NULL);

    if (tex) SDL_DestroyTexture(tex);
    pc_audio_destroy(audio);
    pc_video_destroy(video);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(win);
    SDL_Quit();

    if (disconnected_unexpectedly) {
        show_error_dialog("Phone disconnected.");
        return 1;
    }
    return 0;
}
