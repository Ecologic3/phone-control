#ifndef PHONE_CONTROL_NET_H
#define PHONE_CONTROL_NET_H

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef struct {
    int fd;
    SDL_mutex *write_mtx;
    pid_t server_pid;
    int forwarded_port;
    char serial[128];
    bool used_adb_forward;
} pc_conn_t;

typedef struct {
    uint32_t max_size;
    uint32_t bitrate;
    uint16_t fps;
    uint8_t video_codec;
    uint8_t audio_mode;
    uint32_t flags;
} pc_session_cfg_t;

bool pc_net_read_exact(int fd, void *buf, size_t len);
bool pc_net_write_exact(int fd, const void *buf, size_t len);
bool pc_conn_send(pc_conn_t *c, uint8_t type, const void *payload, uint32_t len);

// TCP connection + PHC1 handshake
bool pc_conn_open_tcp(pc_conn_t *c, const char *host, int port, const char *token, const pc_session_cfg_t *cfg);
void pc_conn_close(pc_conn_t *c);

// ADB & persistent daemon helpers
bool pc_find_dex_path(char *out, size_t out_sz);
bool pc_adb_find_device(const char *requested_serial, char *out_serial, size_t out_sz);
bool pc_conn_open_adb(pc_conn_t *c, const char *serial, const char *dex_path, const pc_session_cfg_t *cfg);

bool pc_load_or_create_token(char *out, size_t out_sz, bool create_if_missing);
bool pc_load_last_host(char *out, size_t out_sz);
void pc_save_last_host(const char *host);
bool pc_load_volume(int *out);
void pc_save_volume(int percent);

bool pc_daemon_start(const char *serial, const char *dex_path, int port, char *out_host, size_t out_host_sz);
bool pc_daemon_stop(const char *host, int port, const char *serial);

#endif
