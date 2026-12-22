#ifndef PHONE_CONTROL_VIDEO_H
#define PHONE_CONTROL_VIDEO_H

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct pc_video pc_video_t;

pc_video_t *pc_video_create(uint32_t new_frame_event_type);
void pc_video_destroy(pc_video_t *v);

bool pc_video_configure(pc_video_t *v, int codec_type, int width, int height);
bool pc_video_decode_packet(pc_video_t *v, const uint8_t *data, size_t len, uint64_t pts_us, uint8_t flags);

// Called on the main SDL render thread
bool pc_video_upload_latest(pc_video_t *v, SDL_Renderer *renderer, SDL_Texture **tex, int *out_w, int *out_h, uint64_t *last_seq);
void pc_video_get_size(pc_video_t *v, int *w, int *h);

#endif
