#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SR_LAN_ABI 1
typedef struct sr_client sr_client;

enum sr_event {
    SR_WAITING = 1, SR_VIEWING, SR_LATENCY, SR_INPUT_BLOCKED, SR_AUDIO_STOPPED, SR_ENDED,
    SR_ROUTE_READY = 7,
    SR_DESKTOP_LOCK = 9, // 1: protected desktop, 0: original desktop resumed. No change of grant.
    SR_CURSOR_SHAPE = 10 // value is the SR/2 cursor shape ID, never a position or input event
};
enum sr_capability {
    SR_CONTROL = 1, SR_AUDIO = 2, SR_DISPLAY = 4, SR_TEXT = 8
};
enum sr_end {
    SR_CANCELLED = 0, SR_INVALID, SR_PERMISSION, SR_NETWORK, SR_TLS, SR_TIMEOUT,
    SR_DENIED, SR_PROTOCOL, SR_DECODE, SR_OVERLOAD, SR_CLOSED, SR_INTERNAL, SR_PUNCH_LOST
};

// Callbacks run on the session worker. value is capabilities on VIEWING,
// milliseconds on LATENCY, and sr_end on ENDED. Copy frame bytes before
// returning 1. Report actual completion separately with sr_decoded.
typedef int32_t (*sr_frame_sink)(void *, uint64_t session, uint64_t frame, const uint8_t *, uint32_t size);
typedef struct sr_callbacks {
    uint32_t size, version;
    void *context;
    void (*event)(void *, uint64_t session, int32_t event, int32_t value);
    sr_frame_sink frame;
} sr_callbacks;

// One handle per attempt. connect copies both UTF-8 strings, starts the worker
// and returns a nonzero session number, or zero on synchronous failure.
// Create/connect/destroy are owner operations. Destroy outside callbacks after
// stopping other callers. It joins the worker and guarantees callback silence.
sr_client *sr_create(const sr_callbacks *callbacks);
// Optional, owner thread before connecting. Copy interleaved 48 kHz stereo
// samples during the callback. Never block the network thread on playback.
typedef void (*sr_audio_sink)(void *, uint64_t session, const int16_t *pcm, uint32_t samples);
void sr_set_audio_sink(sr_client *, sr_audio_sink);
// Optional before connecting. Only a registered sink offers HEVC to the host.
// Receives Annex B without the wire tag. JPEG/AVC still use callbacks.frame.
void sr_set_hevc_sink(sr_client *, sr_frame_sink);
// Optional before connecting. Older hosts retain the default arrow.
void sr_enable_cursor_shape(sr_client *);
uint64_t sr_connect_lan(sr_client *, const char *ip, uint32_t ip_len, const char *code, uint32_t code_len);
// A routed attempt copies a 32-byte binary PSK and optionally a 32-byte relay
// room. SR_ROUTE_READY means TLS is up, not that this session has permission.
// Forward a matching Hub commit only after receiving that event. No desktop
// messages are read or sent until commit, including already buffered grants.
uint64_t sr_connect_route(sr_client *, const char *ip, uint32_t ip_len, int32_t port,
                          const uint8_t *secret, uint32_t secret_len,
                          const uint8_t *room, uint32_t room_len);
// Same commit gate. ip and port are the authenticated Hub signal endpoint.
uint64_t sr_connect_punch(sr_client *, const char *ip, uint32_t ip_len, int32_t port,
                          const uint8_t *secret, uint32_t secret_len,
                          const uint8_t *punch_key, uint32_t key_len);
void sr_commit_route(sr_client *, uint64_t session);
void sr_disconnect(sr_client *, uint64_t session);
void sr_destroy(sr_client *);

// Thread-safe. Commands are rejected before authorization and after termination.
// Use SR/2 actions 1..4 (move, down, up, wheel) and Windows virtual key codes.
int32_t sr_send_pointer(sr_client *, uint64_t session, int32_t action, int32_t button,
                        int32_t x, int32_t y, int32_t wheel);
int32_t sr_send_key(sr_client *, uint64_t session, int32_t down, int32_t key, int32_t extended);
// Enqueue one committed UTF-16BE line (1..1024 code units), without an Enter key.
int32_t sr_send_text(sr_client *, uint64_t session, const uint8_t *bytes, uint32_t length);
void sr_pause_input(sr_client *, uint64_t session, int32_t paused);
void sr_release_input(sr_client *, uint64_t session);
void sr_display_limit(sr_client *, uint64_t session, int32_t width, int32_t height);
void sr_decoded(sr_client *, uint64_t session, uint64_t frame, int32_t success);
// Instead of sr_decoded for a failed HEVC picture and each following in-flight
// HEVC picture. Retire in order, request AVC once and keep the session open.
void sr_video_fallback(sr_client *, uint64_t session, uint64_t frame);

#ifdef __cplusplus
}
#endif
