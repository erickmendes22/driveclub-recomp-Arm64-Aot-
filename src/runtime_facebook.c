/* Facebook dialog availability. The platform has no authenticated Facebook
 * dialog backend, so no dialog instance or CommonDialog ownership is acquired.
 *
 * ABI: Orbital cc408367da6a6ebbf5ac1ac559fefeadc73b2831,
 * tools/ida/db_types.json. Status and error values: shadPS4
 * e94b9798bc52e2454aac07a99dec39fb248a52ea,
 * src/core/libraries/system/commondialog.h. Its Facebook UpdateStatus export
 * also uses CommonDialog::Status (np/np_sns_facebook_dialog.cpp).
 *
 * UpdateStatus is a state query, not an operation returning an error code.
 * With no created dialog, NONE is the real state before and after a rejected
 * Initialize/Open. The title polls this even without any sharing request.
 * Its Open wrapper also proceeds after an Initialize error other than BUSY,
 * so Open must independently reject the absent instance. Never report
 * RUNNING/FINISHED or synthesize authorization/cancellation result fields.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runtime.h"
#include "runtime_dialogs.h"
#include <stdatomic.h>
#include <stdio.h>

static ABI int32_t facebook_initialize(void) {
    static atomic_flag reported=ATOMIC_FLAG_INIT;
    if (!atomic_flag_test_and_set_explicit(&reported,memory_order_relaxed))
        fputs("Facebook dialog: backend unavailable (CommonDialog NOT_SUPPORTED); no dialog created\n",stderr);
    return DIALOG_NOT_SUPPORTED;
}
static ABI uint32_t facebook_update_status(void) { return DIALOG_NONE; }
static ABI int32_t facebook_open(const void *param) {
    (void)param;
    /* No initialized instance exists. Do not interpret an unconfirmed SDK
     * parameter layout or retain any payload when rejecting the request. */
    return DIALOG_NOT_INITIALIZED;
}
static ABI int32_t facebook_get_result(void *out) {
    (void)out;
    /* There was no completed dialog. Keep the opaque caller buffer intact. */
    return DIALOG_NOT_INITIALIZED;
}
static ABI int32_t facebook_not_initialized(void) { return DIALOG_NOT_INITIALIZED; }

static const RuntimeExport exports[]={
    {"sceNpSnsFacebookDialogInitialize",facebook_initialize},
    {"sceNpSnsFacebookDialogUpdateStatus",facebook_update_status},
    {"sceNpSnsFacebookDialogOpen",facebook_open},
    {"sceNpSnsFacebookDialogGetResult",facebook_get_result},
    {"sceNpSnsFacebookDialogClose",facebook_not_initialized},
    {"sceNpSnsFacebookDialogTerminate",facebook_not_initialized},
};
uintptr_t runtime_facebook_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
