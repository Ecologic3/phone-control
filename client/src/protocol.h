#ifndef PHONE_CONTROL_PROTOCOL_H
#define PHONE_CONTROL_PROTOCOL_H

#include <stdint.h>

#define PC_MAGIC "PHC1"
#define PC_DEFAULT_PORT 27189

#define PC_FLAG_AUTH_REQUIRED 1

// Video codecs
#define PC_VCODEC_H264 0
#define PC_VCODEC_HEVC 1

// Audio modes
#define PC_AUDIO_OFF   0
#define PC_AUDIO_OPUS  1
#define PC_AUDIO_PCM16 2

// Server -> Client message types
#define MSG_VIDEO_CONFIG 0x01
#define MSG_VIDEO_PACKET 0x02
#define MSG_AUDIO_CONFIG 0x03
#define MSG_AUDIO_PACKET 0x04
#define MSG_CLIPBOARD    0x05
#define MSG_DEVICE_INFO  0x06
#define MSG_SCREEN_STATE 0x07

// Client -> Server message types
#define CMD_TOUCH            0x10
#define CMD_SCROLL           0x11
#define CMD_KEY              0x12
#define CMD_TEXT             0x13
#define CMD_SET_CLIPBOARD    0x14
#define CMD_SET_SCREEN_POWER 0x15
#define CMD_ACTION           0x16
#define CMD_STOP_DAEMON      0x17

// Actions (CMD_ACTION)
#define ACT_EXPAND_NOTIFICATIONS 1
#define ACT_COLLAPSE_PANELS      2
#define ACT_REQUEST_KEYFRAME     4
#define ACT_WAKE_SCREEN          5

// Touch actions (Android MotionEvent)
#define AMOTION_ACTION_DOWN         0
#define AMOTION_ACTION_UP           1
#define AMOTION_ACTION_MOVE         2
#define AMOTION_ACTION_CANCEL       3
#define AMOTION_ACTION_POINTER_DOWN 5
#define AMOTION_ACTION_POINTER_UP   6

// Key actions (Android KeyEvent)
#define AKEY_ACTION_DOWN 0
#define AKEY_ACTION_UP   1

// Video packet flags
#define VPKT_FLAG_CONFIG   1
#define VPKT_FLAG_KEYFRAME 2

static inline void put_u16_be(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

static inline void put_u32_be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFF);
}

static inline uint16_t get_u16_be(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline uint32_t get_u32_be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline uint64_t get_u64_be(const uint8_t *p) {
    return ((uint64_t)get_u32_be(p) << 32) | get_u32_be(p + 4);
}

#endif
