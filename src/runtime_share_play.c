/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Offline Share Play lifecycle and connection query. No streaming session,
 * peer, controller handoff or network connection is created.
 * ABI: Orbital cc408367da6a6ebbf5ac1ac559fefeadc73b2831,
 * tools/ida/db_types.json (Initialize(heap,size), Terminate()).
 * Heap size / errors: fpPS4 04cefd43e6fddd1ab033e7980cd356d14c964905,
 * src/ps4_libsceshareplay.pas. Output: shadPS4
 * 3af540bc225d403b3a1239f15cf37ab69089aa65,
 * src/core/libraries/share_play/shareplay.h (56-byte non-A result).
 * The public implementations disagree on some inactive identity fields. This
 * backend always returns an entirely zero, dormant result; it does not invent
 * identities or implement the connected-state interpretation of those fields.
 * Optional null-heap initialization follows the same typed public export in
 * AnyPS5 01022f9a71c9715a72b02c8eb278141a2e7e2a44,
 * core/libs/prx/libSceSharePlay/Export.cpp; here the host also owns and releases
 * a real work allocation. This does not reproduce the console daemon.
 */
#include "runtime.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#define SHARE_INVALID_ARGUMENT ((int32_t)UINT32_C(0x810e0001))
#define SHARE_OUT_OF_MEMORY ((int32_t)UINT32_C(0x810e0002))
#define SHARE_ALREADY_INITIALIZED ((int32_t)UINT32_C(0x810e0003))
#define SHARE_NOT_INITIALIZED ((int32_t)UINT32_C(0x810e0004))
#define SHARE_HEAP_SIZE (6u * 1024u)
#define SHARE_DORMANT 0

typedef struct {
    int32_t status, mode;
    char host_online_id[16];
    int32_t host_user_id;
    char visitor_online_id[16];
    int32_t visitor_user_id;
    int32_t reserved[2];
} ShareConnectionInfo;
_Static_assert(sizeof(ShareConnectionInfo)==0x38,"Share Play non-A output ABI");
_Static_assert(offsetof(ShareConnectionInfo,status)==0,"Share Play status ABI");
_Static_assert(offsetof(ShareConnectionInfo,mode)==4,"Share Play mode ABI");

static pthread_mutex_t share_mutex=PTHREAD_MUTEX_INITIALIZER;
static int share_initialized;
static void *share_owned_heap;

static ABI int32_t share_initialize(void *heap,size_t heap_size) {
    pthread_mutex_lock(&share_mutex);
    if (share_initialized) { pthread_mutex_unlock(&share_mutex); return SHARE_ALREADY_INITIALIZED; }
    if (heap && heap_size<SHARE_HEAP_SIZE) {
        pthread_mutex_unlock(&share_mutex); return SHARE_INVALID_ARGUMENT;
    }
    // A supplied work area stays owned by the caller. With no work area, keep
    // an internal one for this library instance, released by Terminate.
    if (!heap) {
        share_owned_heap=calloc(1,SHARE_HEAP_SIZE);
        if (!share_owned_heap) { pthread_mutex_unlock(&share_mutex); return SHARE_OUT_OF_MEMORY; }
    }
    share_initialized=1;
    pthread_mutex_unlock(&share_mutex);
    puts("SharePlay: initialized offline; connection remains dormant, no sharing session");
    return 0;
}

static ABI int32_t share_terminate(void) {
    pthread_mutex_lock(&share_mutex);
    if (!share_initialized) { pthread_mutex_unlock(&share_mutex); return SHARE_NOT_INITIALIZED; }
    void *owned=share_owned_heap;
    share_owned_heap=NULL;
    share_initialized=0;
    pthread_mutex_unlock(&share_mutex);
    free(owned);
    return 0;
}

static ABI int32_t share_connection_info(void *info) {
    pthread_mutex_lock(&share_mutex);
    if (!share_initialized) { pthread_mutex_unlock(&share_mutex); return SHARE_NOT_INITIALIZED; }
    if (!info) { pthread_mutex_unlock(&share_mutex); return SHARE_INVALID_ARGUMENT; }
    const ShareConnectionInfo dormant={.status=SHARE_DORMANT};
    memcpy(info,&dormant,sizeof(dormant));
    pthread_mutex_unlock(&share_mutex);
    return 0;
}

static const RuntimeExport exports[]={
    {"sceSharePlayInitialize",share_initialize},
    {"sceSharePlayTerminate",share_terminate},
    {"sceSharePlayGetCurrentConnectionInfo",share_connection_info},
};
uintptr_t runtime_share_play_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
