#ifndef PHONE_CONTROL_AUDIO_H
#define PHONE_CONTROL_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PC_AUDIO_DEFAULT_VOLUME 50 // about -18 dB
#define PC_AUDIO_VOLUME_STEP    10

typedef struct pc_audio pc_audio_t;

pc_audio_t *pc_audio_create(void);
void pc_audio_destroy(pc_audio_t *a);
bool pc_audio_configure(pc_audio_t *a, int codec, int sample_rate, int channels);
int pc_audio_push_packet(pc_audio_t *a, const uint8_t *data, size_t len, int *out_peak);
void pc_audio_set_muted(pc_audio_t *a, bool muted);
bool pc_audio_is_muted(pc_audio_t *a);
void pc_audio_set_volume(pc_audio_t *a, int percent);
int pc_audio_get_volume(pc_audio_t *a);

#endif
