#include "video.h"
#include "protocol.h"

#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct pc_video {
    AVCodecContext *ctx;
    AVPacket *pkt;
    AVFrame *frame;
    struct SwsContext *sws;
    int sws_w, sws_h, sws_fmt;

    // Pending CSD (SPS/PPS) prepended to first frame if delivered separately
    uint8_t *csd;
    size_t csd_len;

    SDL_mutex *mtx;
    uint8_t *y_plane;
    uint8_t *u_plane;
    uint8_t *v_plane;
    int frame_w;
    int frame_h;
    uint64_t frame_seq;

    uint32_t new_frame_event_type;
};

pc_video_t *pc_video_create(uint32_t new_frame_event_type) {
    pc_video_t *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->mtx = SDL_CreateMutex();
    v->pkt = av_packet_alloc();
    v->frame = av_frame_alloc();
    v->new_frame_event_type = new_frame_event_type;
    return v;
}

static void video_close_codec(pc_video_t *v) {
    if (v->ctx) {
        avcodec_free_context(&v->ctx);
    }
    if (v->sws) {
        sws_freeContext(v->sws);
        v->sws = NULL;
    }
    free(v->csd);
    v->csd = NULL;
    v->csd_len = 0;
}

void pc_video_destroy(pc_video_t *v) {
    if (!v) return;
    video_close_codec(v);
    av_packet_free(&v->pkt);
    av_frame_free(&v->frame);
    free(v->y_plane);
    free(v->u_plane);
    free(v->v_plane);
    if (v->mtx) SDL_DestroyMutex(v->mtx);
    free(v);
}

bool pc_video_configure(pc_video_t *v, int codec_type, int width, int height) {
    video_close_codec(v);

    enum AVCodecID cid = (codec_type == PC_VCODEC_HEVC) ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
    const AVCodec *codec = avcodec_find_decoder(cid);
    if (!codec) {
        fprintf(stderr, "[video] decoder not found for codec %d\n", codec_type);
        return false;
    }

    v->ctx = avcodec_alloc_context3(codec);
    if (!v->ctx) return false;

    v->ctx->width = width;
    v->ctx->height = height;
    // Ultra-low-latency settings: zero frame buffering, slice-only threading
    v->ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    v->ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    v->ctx->thread_type = FF_THREAD_SLICE;
    v->ctx->thread_count = 4;

    if (avcodec_open2(v->ctx, codec, NULL) < 0) {
        fprintf(stderr, "[video] avcodec_open2 failed\n");
        avcodec_free_context(&v->ctx);
        return false;
    }

    SDL_LockMutex(v->mtx);
    v->frame_w = width;
    v->frame_h = height;
    SDL_UnlockMutex(v->mtx);
    return true;
}

static void store_yuv_frame(pc_video_t *v, AVFrame *f) {
    int w = f->width;
    int h = f->height;
    int uv_w = (w + 1) / 2;
    int uv_h = (h + 1) / 2;

    SDL_LockMutex(v->mtx);
    if (v->frame_w != w || v->frame_h != h || !v->y_plane) {
        free(v->y_plane);
        free(v->u_plane);
        free(v->v_plane);
        v->y_plane = malloc((size_t)w * (size_t)h);
        v->u_plane = malloc((size_t)uv_w * (size_t)uv_h);
        v->v_plane = malloc((size_t)uv_w * (size_t)uv_h);
        v->frame_w = w;
        v->frame_h = h;
    }

    if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
        for (int row = 0; row < h; row++) {
            memcpy(v->y_plane + (size_t)row * w, f->data[0] + (size_t)row * f->linesize[0], (size_t)w);
        }
        for (int row = 0; row < uv_h; row++) {
            memcpy(v->u_plane + (size_t)row * uv_w, f->data[1] + (size_t)row * f->linesize[1], (size_t)uv_w);
            memcpy(v->v_plane + (size_t)row * uv_w, f->data[2] + (size_t)row * f->linesize[2], (size_t)uv_w);
        }
    } else {
        if (!v->sws || v->sws_w != w || v->sws_h != h || v->sws_fmt != f->format) {
            if (v->sws) sws_freeContext(v->sws);
            v->sws = sws_getContext(w, h, f->format, w, h, AV_PIX_FMT_YUV420P,
                                    SWS_FAST_BILINEAR, NULL, NULL, NULL);
            v->sws_w = w;
            v->sws_h = h;
            v->sws_fmt = f->format;
        }
        if (v->sws) {
            uint8_t *dst_data[3] = { v->y_plane, v->u_plane, v->v_plane };
            int dst_lines[3] = { w, uv_w, uv_w };
            sws_scale(v->sws, (const uint8_t *const *)f->data, f->linesize, 0, h, dst_data, dst_lines);
        }
    }

    v->frame_seq++;
    SDL_UnlockMutex(v->mtx);

    if (v->new_frame_event_type != (uint32_t)-1) {
        SDL_Event ev;
        SDL_zero(ev);
        ev.type = v->new_frame_event_type;
        SDL_PushEvent(&ev);
    }
}

bool pc_video_decode_packet(pc_video_t *v, const uint8_t *data, size_t len, uint64_t pts_us, uint8_t flags) {
    if (!v || !v->ctx || len == 0) return false;

    if (flags & VPKT_FLAG_CONFIG) {
        free(v->csd);
        v->csd = malloc(len);
        if (v->csd) {
            memcpy(v->csd, data, len);
            v->csd_len = len;
        }
        return true;
    }

    uint8_t *merged = NULL;
    const uint8_t *src = data;
    size_t src_len = len;
    if (v->csd && v->csd_len > 0) {
        merged = malloc(v->csd_len + len + AV_INPUT_BUFFER_PADDING_SIZE);
        if (!merged) return false;
        memcpy(merged, v->csd, v->csd_len);
        memcpy(merged + v->csd_len, data, len);
        memset(merged + v->csd_len + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        src = merged;
        src_len = v->csd_len + len;
        free(v->csd);
        v->csd = NULL;
        v->csd_len = 0;
    } else {
        merged = malloc(len + AV_INPUT_BUFFER_PADDING_SIZE);
        if (!merged) return false;
        memcpy(merged, data, len);
        memset(merged + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        src = merged;
        src_len = len;
    }

    av_packet_unref(v->pkt);
    v->pkt->data = (uint8_t *)src;
    v->pkt->size = (int)src_len;
    v->pkt->pts = (int64_t)pts_us;
    if (flags & VPKT_FLAG_KEYFRAME) {
        v->pkt->flags |= AV_PKT_FLAG_KEY;
    }

    int ret = avcodec_send_packet(v->ctx, v->pkt);
    free(merged);
    if (ret < 0) {
        return false;
    }

    bool decoded = false;
    while (ret >= 0) {
        ret = avcodec_receive_frame(v->ctx, v->frame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        }
        if (ret < 0) break;
        store_yuv_frame(v, v->frame);
        av_frame_unref(v->frame);
        decoded = true;
    }
    return decoded;
}

bool pc_video_upload_latest(pc_video_t *v, SDL_Renderer *renderer, SDL_Texture **tex,
                            int *out_w, int *out_h, uint64_t *last_seq) {
    SDL_LockMutex(v->mtx);
    if (!v->y_plane || v->frame_seq == *last_seq || v->frame_w <= 0 || v->frame_h <= 0) {
        SDL_UnlockMutex(v->mtx);
        return false;
    }

    int w = v->frame_w;
    int h = v->frame_h;
    int uv_w = (w + 1) / 2;

    if (*tex) {
        int tw = 0, th = 0;
        SDL_QueryTexture(*tex, NULL, NULL, &tw, &th);
        if (tw != w || th != h) {
            SDL_DestroyTexture(*tex);
            *tex = NULL;
        }
    }
    if (!*tex) {
        *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, w, h);
    }
    if (*tex) {
        SDL_UpdateYUVTexture(*tex, NULL,
                             v->y_plane, w,
                             v->u_plane, uv_w,
                             v->v_plane, uv_w);
    }
    *out_w = w;
    *out_h = h;
    *last_seq = v->frame_seq;
    SDL_UnlockMutex(v->mtx);
    return *tex != NULL;
}

void pc_video_get_size(pc_video_t *v, int *w, int *h) {
    SDL_LockMutex(v->mtx);
    *w = v->frame_w;
    *h = v->frame_h;
    SDL_UnlockMutex(v->mtx);
}
