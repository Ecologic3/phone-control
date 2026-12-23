#include "audio.h"
#include "protocol.h"

#include <SDL2/SDL.h>
#include <opus/opus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Ring buffer sized for ~160ms of 48kHz stereo PCM16 (48000 * 2 * 2 * 0.16 = 30720 bytes)
#define AUDIO_RING_CAPACITY (64 * 1024)
#define AUDIO_TARGET_BYTES  (48000 * 2 * 2 * 30 / 1000)  // 30ms target latency
#define AUDIO_MAX_LAT_BYTES (48000 * 2 * 2 * 85 / 1000)  // trim if >85ms queued

struct pc_audio {
    SDL_AudioDeviceID dev;
    OpusDecoder *opus;
    int codec;
    int sample_rate;
    int channels;
    bool muted;
    int volume;
    float gain;
    bool priming;

    SDL_mutex *mtx;
    uint8_t ring[AUDIO_RING_CAPACITY];
    size_t rpos;
    size_t wpos;
    size_t avail;

    int16_t decode_buf[5760 * 2]; // up to 120ms stereo Opus frame
};

static void audio_callback(void *userdata, Uint8 *stream, int len) {
    pc_audio_t *a = (pc_audio_t *)userdata;
    size_t want = (size_t)len;

    SDL_LockMutex(a->mtx);
    if (a->priming) {
        if (a->avail >= AUDIO_TARGET_BYTES) {
            a->priming = false;
        } else {
            SDL_UnlockMutex(a->mtx);
            memset(stream, 0, want);
            return;
        }
    }

    size_t take = a->avail < want ? a->avail : want;
    if (take > 0) {
        size_t first = AUDIO_RING_CAPACITY - a->rpos;
        if (first > take) first = take;
        if (!a->muted) {
            memcpy(stream, a->ring + a->rpos, first);
            if (take > first) {
                memcpy(stream + first, a->ring, take - first);
            }
            if (a->volume < 100) {
                int16_t *pcm = (int16_t *)stream;
                for (size_t i = 0; i < take / 2; i++) {
                    pcm[i] = (int16_t)((float)pcm[i] * a->gain);
                }
            }
        } else {
            memset(stream, 0, take);
        }
        a->rpos = (a->rpos + take) % AUDIO_RING_CAPACITY;
        a->avail -= take;
    }
    if (take < want) {
        memset(stream + take, 0, want - take);
        if (a->avail == 0) {
            a->priming = true;
        }
    }
    SDL_UnlockMutex(a->mtx);
}

static void ring_push(pc_audio_t *a, const uint8_t *pcm, size_t bytes) {
    if (bytes == 0 || bytes >= AUDIO_RING_CAPACITY) return;
    SDL_LockMutex(a->mtx);
    // Keep audio latency tight: drop oldest excess if buffer drifted past max threshold
    if (a->avail + bytes > AUDIO_MAX_LAT_BYTES) {
        size_t target = AUDIO_TARGET_BYTES;
        if (a->avail > target) {
            size_t drop = a->avail - target;
            a->rpos = (a->rpos + drop) % AUDIO_RING_CAPACITY;
            a->avail -= drop;
        }
    }
    if (a->avail + bytes > AUDIO_RING_CAPACITY) {
        size_t drop = (a->avail + bytes) - AUDIO_RING_CAPACITY;
        a->rpos = (a->rpos + drop) % AUDIO_RING_CAPACITY;
        a->avail -= drop;
    }
    size_t first = AUDIO_RING_CAPACITY - a->wpos;
    if (first > bytes) first = bytes;
    memcpy(a->ring + a->wpos, pcm, first);
    if (bytes > first) {
        memcpy(a->ring, pcm + first, bytes - first);
    }
    a->wpos = (a->wpos + bytes) % AUDIO_RING_CAPACITY;
    a->avail += bytes;
    SDL_UnlockMutex(a->mtx);
}

pc_audio_t *pc_audio_create(void) {
    pc_audio_t *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->mtx = SDL_CreateMutex();
    a->priming = true;
    pc_audio_set_volume(a, PC_AUDIO_DEFAULT_VOLUME);
    return a;
}

static void audio_reset_internal(pc_audio_t *a) {
    if (a->dev) {
        SDL_CloseAudioDevice(a->dev);
        a->dev = 0;
    }
    if (a->opus) {
        opus_decoder_destroy(a->opus);
        a->opus = NULL;
    }
    SDL_LockMutex(a->mtx);
    a->rpos = a->wpos = a->avail = 0;
    a->priming = true;
    SDL_UnlockMutex(a->mtx);
}

void pc_audio_destroy(pc_audio_t *a) {
    if (!a) return;
    audio_reset_internal(a);
    if (a->mtx) SDL_DestroyMutex(a->mtx);
    free(a);
}

bool pc_audio_configure(pc_audio_t *a, int codec, int sample_rate, int channels) {
    audio_reset_internal(a);
    if (codec == PC_AUDIO_OFF || sample_rate <= 0 || channels <= 0) return false;

    a->codec = codec;
    a->sample_rate = sample_rate;
    a->channels = channels;

    if (codec == PC_AUDIO_OPUS) {
        int err = 0;
        a->opus = opus_decoder_create(sample_rate, channels, &err);
        if (err != OPUS_OK || !a->opus) {
            fprintf(stderr, "[audio] opus_decoder_create failed: %d\n", err);
            return false;
        }
    }

    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = sample_rate;
    want.format = AUDIO_S16SYS;
    want.channels = (Uint8)channels;
    want.samples = 480; // 10ms period at 48kHz
    want.callback = audio_callback;
    want.userdata = a;

    a->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!a->dev) {
        fprintf(stderr, "[audio] SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
        audio_reset_internal(a);
        return false;
    }
    SDL_PauseAudioDevice(a->dev, 0);
    return true;
}

int pc_audio_push_packet(pc_audio_t *a, const uint8_t *data, size_t len, int *out_peak) {
    if (!a || !a->dev || len == 0) return 0;

    if (a->codec == PC_AUDIO_PCM16) {
        if (out_peak) {
            const int16_t *pcm = (const int16_t *)data;
            size_t cnt = len / 2;
            int peak = 0;
            for (size_t i = 0; i < cnt; i++) {
                int v = pcm[i] < 0 ? -pcm[i] : pcm[i];
                if (v > peak) peak = v;
            }
            *out_peak = peak;
        }
        ring_push(a, data, len);
        return (int)(len / (size_t)(a->channels * 2));
    } else if (a->codec == PC_AUDIO_OPUS && a->opus) {
        int samples = opus_decode(a->opus, data, (opus_int32)len, a->decode_buf, 5760, 0);
        if (samples > 0) {
            if (out_peak) {
                int peak = 0;
                int cnt = samples * a->channels;
                for (int i = 0; i < cnt; i++) {
                    int v = a->decode_buf[i] < 0 ? -a->decode_buf[i] : a->decode_buf[i];
                    if (v > peak) peak = v;
                }
                *out_peak = peak;
            }
            size_t bytes = (size_t)samples * (size_t)a->channels * sizeof(int16_t);
            ring_push(a, (const uint8_t *)a->decode_buf, bytes);
            return samples;
        }
        return samples; // negative Opus error code
    }
    return 0;
}

void pc_audio_set_muted(pc_audio_t *a, bool muted) {
    if (!a) return;
    SDL_LockMutex(a->mtx);
    a->muted = muted;
    SDL_UnlockMutex(a->mtx);
}

bool pc_audio_is_muted(pc_audio_t *a) {
    if (!a) return true;
    SDL_LockMutex(a->mtx);
    bool m = a->muted;
    SDL_UnlockMutex(a->mtx);
    return m;
}

void pc_audio_set_volume(pc_audio_t *a, int percent) {
    if (!a) return;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    float level = (float)percent / 100.0f;
    SDL_LockMutex(a->mtx);
    a->volume = percent;
    a->gain = level * level * level; // cubic taper, matches perceived loudness
    SDL_UnlockMutex(a->mtx);
}

int pc_audio_get_volume(pc_audio_t *a) {
    if (!a) return 0;
    SDL_LockMutex(a->mtx);
    int v = a->volume;
    SDL_UnlockMutex(a->mtx);
    return v;
}
