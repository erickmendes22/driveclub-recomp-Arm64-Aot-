/* Offline GameLiveStreaming status service. This component owns a local
 * lifecycle and answers whether this process is broadcasting; it does not
 * implement a console encoder, broadcast session, social account or server.
 *
 * Primary ABI references (implementations containing success stubs are NOT
 * used as behavioral contracts):
 * - Orbital cc408367da6a6ebbf5ac1ac559fefeadc73b2831,
 *   tools/ida/db_types.json: Initialize(size_t), boolean policy arguments,
 *   GetProgramInfo(output), PostSocialMessage(const char*), Terminate(void).
 * - fpPS4 04cefd43e6fddd1ab033e7980cd356d14c964905,
 *   src/ps4_libscegamelivestreaming.pas: error values and 72-byte status v1.
 * - shadPS4 e94b9798bc52e2454aac07a99dec39fb248a52ea,
 *   src/core/libraries/game_live_streaming/gamelivestreaming.h: status v1.
 *
 * AnyPS5 dcdfbef70008b4892048784b217f63ed1c286f5b,
 * docs/dev/debt/libSceGameLiveStreaming.md documents decoded lifecycle and
 * pointer checks for a later, compatible export, including exact heapSize
 * 0x4000. That is not evidence of a universal PS4 minimum/alignment rule.
 * This facade explicitly supports the 0x4000 request used by this title;
 * other sizes return NOT_SUPPORTED rather than inventing such a rule.
 *
 * GetCurrentStatus is useful even without an encoder: it returns the actual
 * local state (no broadcast, no viewers, no broadcasting user). This title
 * reads that output without checking the return value after initialization.
 * The other imported operations never claim to transmit or publish data.
 * None of these eight APIs accepts a callback. The separate RegisterCallback
 * and CheckCallback exports are not implemented or falsely acknowledged.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#define LIVE_INVALID_PARAM   ((int32_t)UINT32_C(0x80a00002))
#define LIVE_INVALID_STATUS  ((int32_t)UINT32_C(0x80a00003))
#define LIVE_NOT_INITIALIZED ((int32_t)UINT32_C(0x80a00004))
#define LIVE_OUT_OF_MEMORY   ((int32_t)UINT32_C(0x80a00006))
#define LIVE_NOT_FOUND       ((int32_t)UINT32_C(0x80a00007))
#define LIVE_NOT_SUPPORTED   ((int32_t)UINT32_C(0x80a00008))
#define LIVE_SUPPORTED_HEAP_SIZE UINT64_C(0x4000)

typedef struct {
    uint8_t is_on_air;
    uint8_t alignment[3];
    uint32_t spectator_count;
    int32_t user_id;
    uint8_t reserved[60];
} LiveStatus;
_Static_assert(sizeof(LiveStatus)==72,"GameLiveStreaming status v1 size");
_Static_assert(offsetof(LiveStatus,is_on_air)==0,"status v1 on-air offset");
_Static_assert(offsetof(LiveStatus,spectator_count)==4,"status v1 viewer offset");
_Static_assert(offsetof(LiveStatus,user_id)==8,"status v1 user offset");

static pthread_mutex_t live_mutex=PTHREAD_MUTEX_INITIALIZER;
/* The requested heap is host-private. No pointer to it is exposed to guest
 * code, and no codec/session is implied by allocating this local state. */
static LiveStatus *live_heap;

static ABI int32_t live_initialize(uint64_t heap_size) {
    if (heap_size!=LIVE_SUPPORTED_HEAP_SIZE) return LIVE_NOT_SUPPORTED;
    pthread_mutex_lock(&live_mutex);
    if (live_heap) {
        pthread_mutex_unlock(&live_mutex);
        return LIVE_INVALID_STATUS;
    }
    LiveStatus *next=calloc(1,(size_t)heap_size);
    if (!next) {
        pthread_mutex_unlock(&live_mutex);
        return LIVE_OUT_OF_MEMORY;
    }
    next->user_id=-1; /* No user has an active broadcast. */
    live_heap=next;
    pthread_mutex_unlock(&live_mutex);
    static atomic_flag reported=ATOMIC_FLAG_INIT;
    if (!atomic_flag_test_and_set_explicit(&reported,memory_order_relaxed))
        fputs("GameLiveStreaming: local offline status initialized; broadcasting, server recording and social publishing unavailable\n",stderr);
    return 0;
}

static ABI int32_t live_terminate(void) {
    pthread_mutex_lock(&live_mutex);
    if (!live_heap) {
        pthread_mutex_unlock(&live_mutex);
        return LIVE_NOT_INITIALIZED;
    }
    free(live_heap);
    live_heap=NULL;
    pthread_mutex_unlock(&live_mutex);
    return 0;
}

static ABI int32_t live_get_status(LiveStatus *out) {
    pthread_mutex_lock(&live_mutex);
    const int32_t result=!live_heap ? LIVE_NOT_INITIALIZED : !out ? LIVE_INVALID_PARAM : 0;
    /* memcpy also supports a caller-owned unaligned output buffer. Copy only
     * this version's 72-byte ABI, including initialized padding/reserved bytes. */
    if (!result) memcpy(out,live_heap,sizeof(*out));
    pthread_mutex_unlock(&live_mutex);
    return result;
}

static int32_t live_unavailable(void) {
    pthread_mutex_lock(&live_mutex);
    const int32_t result=live_heap ? LIVE_NOT_SUPPORTED : LIVE_NOT_INITIALIZED;
    pthread_mutex_unlock(&live_mutex);
    return result;
}
static ABI int32_t live_enable(bool enabled) {
    (void)enabled;
    return live_unavailable();
}
static ABI int32_t live_permit(bool permitted) {
    (void)permitted;
    return live_unavailable();
}
static ABI int32_t live_permit_recording(bool permitted) {
    (void)permitted;
    return live_unavailable();
}

static ABI int32_t live_get_program(void *out) {
    pthread_mutex_lock(&live_mutex);
    const int32_t result=!live_heap ? LIVE_NOT_INITIALIZED : !out ? LIVE_INVALID_PARAM : LIVE_NOT_FOUND;
    /* There is no current program. Its SDK layout is intentionally opaque;
     * on error, leave the caller's output untouched rather than guessing a
     * large structure size or inventing a program identifier/URL/title. */
    pthread_mutex_unlock(&live_mutex);
    return result;
}
static ABI int32_t live_post_message(const char *message) {
    pthread_mutex_lock(&live_mutex);
    const int32_t result=!live_heap ? LIVE_NOT_INITIALIZED : !message ? LIVE_INVALID_PARAM : LIVE_NOT_SUPPORTED;
    /* An unavailable publisher neither reads/retains payloads nor invokes a
     * guest callback. In particular no asynchronous success is fabricated. */
    pthread_mutex_unlock(&live_mutex);
    return result;
}

static const RuntimeExport exports[]={
    {"sceGameLiveStreamingInitialize",live_initialize},
    {"sceGameLiveStreamingTerminate",live_terminate},
    {"sceGameLiveStreamingGetCurrentStatus",live_get_status},
    {"sceGameLiveStreamingEnableLiveStreaming",live_enable},
    {"sceGameLiveStreamingPermitLiveStreaming",live_permit},
    {"sceGameLiveStreamingPermitServerSideRecording",live_permit_recording},
    {"sceGameLiveStreamingGetProgramInfo",live_get_program},
    {"sceGameLiveStreamingPostSocialMessage",live_post_message},
};
uintptr_t runtime_live_streaming_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
