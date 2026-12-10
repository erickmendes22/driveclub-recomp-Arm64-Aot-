/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Companion second-screen service is unavailable in this Android runtime.
 * Initialize2 fails explicitly, so callers can retain their offline path;
 * no HTTP listener, event queue or guest callback is created.
 * Signatures: Orbital cc408367da6a6ebbf5ac1ac559fefeadc73b2831,
 * tools/ida/db_types.json. Errors: shadPS4
 * 3af540bc225d403b3a1239f15cf37ab69089aa65,
 * src/core/libraries/companion/companion_error.h.
 * NOT_CONNECTED is this port's operational result for the absent service,
 * not a claim to reproduce every console initialization failure.
 */
#include "runtime.h"
#include <stdatomic.h>
#include <stdio.h>

#define COMPANION_INVALID_PARAM ((int32_t)UINT32_C(0x80e40004))
#define COMPANION_NOT_INITIALIZED ((int32_t)UINT32_C(0x80e40006))
#define COMPANION_NOT_CONNECTED ((int32_t)UINT32_C(0x80e4000d))

static ABI int32_t companion_initialize(const void *option) {
    if (!option) return COMPANION_INVALID_PARAM;
    // Do not dereference an option layout or claim to initialize a server
    // when there is no backend to consume that configuration.
    static atomic_flag reported=ATOMIC_FLAG_INIT;
    if (!atomic_flag_test_and_set_explicit(&reported,memory_order_relaxed))
        puts("Companion: second-screen service unavailable; Initialize2 returns NOT_CONNECTED");
    return COMPANION_NOT_CONNECTED;
}
static ABI int32_t companion_not_initialized(void) { return COMPANION_NOT_INITIALIZED; }
static ABI int32_t companion_register_request(uintptr_t callback,void *argument) {
    (void)callback; (void)argument;
    return COMPANION_NOT_INITIALIZED;
}
static ABI int32_t companion_get_event(void *event) {
    (void)event; /* No event is synthesized and no caller bytes are modified. */
    return COMPANION_NOT_INITIALIZED;
}
static const RuntimeExport exports[]={
    {"sceCompanionHttpdInitialize2",companion_initialize},
    {"sceCompanionHttpdRegisterRequestCallback2",companion_register_request},
    {"sceCompanionHttpdUnregisterRequestCallback",companion_not_initialized},
    {"sceCompanionHttpdStart",companion_not_initialized},
    {"sceCompanionHttpdStop",companion_not_initialized},
    {"sceCompanionHttpdTerminate",companion_not_initialized},
    {"sceCompanionHttpdGetEvent",companion_get_event},
};
uintptr_t runtime_companion_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
