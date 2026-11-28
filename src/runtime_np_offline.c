/* Explicitly unavailable online operations and console identity.
 *
 * Primary references:
 * - Orbital cc408367da6a6ebbf5ac1ac559fefeadc73b2831,
 *   tools/ida/db_types.json: NpInGameMessage Initialize(size_t,option),
 *   CreateHandle(context), DeleteHandle(context,handle), PrepareA with five
 *   arguments, SendDataA with four, and NpLookupCreateRequest(titleContext).
 *   The local title's legacy Prepare/SendData callsites independently confirm
 *   the same argument positions. Their payloads and callback invocation ABI
 *   are intentionally opaque here: no available session can consume them.
 * - shadPS4 e94b9798bc52e2454aac07a99dec39fb248a52ea,
 *   src/core/libraries/np/np_error.h: the NP error constants below.
 *   src/core/libraries/kernel/kernel.cpp: GetOpenPsId takes one 16-byte output
 *   pointer. Its constant dummy identity is not copied by this runtime.
 *
 * No PSN sign-in or online transport exists in this port. Initialization
 * therefore fails before allocating a context. Every handle operation then
 * reports that its library context does not exist. No guest callback is
 * retained, called as a host function, or completed with a fabricated event.
 * The title checks these failures before entering its prepared/online path.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include <stdatomic.h>
#include <stdio.h>

#define NP_MESSAGE_CONTEXT_NOT_FOUND ((int32_t)UINT32_C(0x80552b03))
#define NP_MESSAGE_NOT_SIGNED_IN     ((int32_t)UINT32_C(0x80552b04))
#define NP_LOOKUP_NO_LOGIN           ((int32_t)UINT32_C(0x80550705))
/* Generic runtime kernel errors (FreeBSD numbering), not invented errors
 * specific to OpenPsId. Android has no PS4 console identity to return. */
#define OPENPSID_INVALID_ARGUMENT    ((int32_t)UINT32_C(0x80020016))
#define OPENPSID_UNAVAILABLE         ((int32_t)UINT32_C(0x8002004e))

static ABI int32_t np_message_initialize(uint64_t pool_size,const void *option) {
    (void)pool_size;
    (void)option;
    /* The unavailable sign-in prerequisite is evaluated before attempting
     * allocation or inspecting an optional SDK structure. Do not invent a
     * pool-size minimum/alignment or an option layout from the one observed
     * Initialize(0x4000,NULL) request. No context ID is issued on failure. */
    static atomic_flag reported=ATOMIC_FLAG_INIT;
    if (!atomic_flag_test_and_set_explicit(&reported,memory_order_relaxed))
        fputs("NP InGameMessage: unavailable while signed out; no context or callback registered\n",stderr);
    return NP_MESSAGE_NOT_SIGNED_IN;
}
static ABI int32_t np_message_create_handle(int32_t context) {
    (void)context;
    return NP_MESSAGE_CONTEXT_NOT_FOUND;
}
static ABI int32_t np_message_delete_handle(int32_t context,int32_t handle) {
    (void)context;
    (void)handle;
    return NP_MESSAGE_CONTEXT_NOT_FOUND;
}
static ABI int32_t np_message_prepare(int32_t context,int32_t handle,
                                      const void *reserved,uintptr_t callback,void *user_arg) {
    (void)context;
    (void)handle;
    (void)reserved;
    (void)callback;
    (void)user_arg;
    return NP_MESSAGE_CONTEXT_NOT_FOUND;
}
static ABI int32_t np_message_send(int32_t context,const void *to,
                                   const void *from,const void *message) {
    (void)context;
    (void)to;
    (void)from;
    (void)message;
    return NP_MESSAGE_CONTEXT_NOT_FOUND;
}
static ABI int32_t np_lookup_create_request(int32_t title_context) {
    (void)title_context;
    /* No authenticated user is available, regardless of the local title
     * context. Return a failed request creation, never a usable request ID. */
    static atomic_flag reported=ATOMIC_FLAG_INIT;
    if (!atomic_flag_test_and_set_explicit(&reported,memory_order_relaxed))
        fputs("NP Lookup: request unavailable while signed out (COMMUNITY_NO_LOGIN)\n",stderr);
    return NP_LOOKUP_NO_LOGIN;
}
static ABI int32_t kernel_get_open_psid(void *out) {
    if (!out) return OPENPSID_INVALID_ARGUMENT;
    static atomic_flag reported=ATOMIC_FLAG_INIT;
    if (!atomic_flag_test_and_set_explicit(&reported,memory_order_relaxed))
        fputs("OpenPsId: console identity unavailable (runtime ENOSYS); output preserved\n",stderr);
    return OPENPSID_UNAVAILABLE;
}

static const RuntimeExport exports[]={
    {"sceNpInGameMessageInitialize",np_message_initialize},
    {"sceNpInGameMessageCreateHandle",np_message_create_handle},
    {"sceNpInGameMessageDeleteHandle",np_message_delete_handle},
    {"sceNpInGameMessagePrepare",np_message_prepare},
    {"sceNpInGameMessageSendData",np_message_send},
    {"sceNpLookupCreateRequest",np_lookup_create_request},
    {"sceKernelGetOpenPsId",kernel_get_open_psid},
};
uintptr_t runtime_np_offline_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
