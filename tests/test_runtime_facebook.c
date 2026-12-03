/* cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -ffunction-sections -fdata-sections \
 *   -I. tests/test_runtime_facebook.c src/runtime_facebook.c src/runtime.c \
 *   -Wl,--gc-sections -pthread -o out/test-runtime-facebook
 * Production exports are exercised through scoped NIDs. No UI, fake result,
 * console module or private executable fixture is used. */
#include "../src/runtime.h"
#include "../src/runtime_dialogs.h"
#include <assert.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

uintptr_t runtime_facebook_resolve(const char *name);
typedef int32_t (ABI *Operation)(void);
typedef uint32_t (ABI *Status)(void);
typedef int32_t (ABI *Open)(const void *);
typedef int32_t (ABI *GetResult)(void *);

int main(void) {
    alarm(10);
    Operation initialize=(Operation)runtime_facebook_resolve("tdQArULbNQk#arbitrary#tags");
    Operation close_dialog=(Operation)runtime_facebook_resolve("YSUOhyK9Jd4#arbitrary#tags");
    Operation terminate=(Operation)runtime_facebook_resolve("cdqOFyupRS4#arbitrary#tags");
    Status status=(Status)runtime_facebook_resolve("fjV7C8H0Y8k#arbitrary#tags");
    Open open_dialog=(Open)runtime_facebook_resolve("Hi3onqHSN6M#arbitrary#tags");
    GetResult result=(GetResult)runtime_facebook_resolve("AifdcI1aKas#arbitrary#tags");
    assert(initialize && close_dialog && terminate && status && open_dialog && result);
    assert(!runtime_facebook_resolve("unknown####"));

    unsigned char param[80],param_before[80],output[128],output_before[128];
    memset(param,0x5a,sizeof(param)); memcpy(param_before,param,sizeof(param));
    memset(output,0xa5,sizeof(output)); memcpy(output_before,output,sizeof(output));
    /* The normal service update polls before any Initialize or Open. */
    assert(status()==DIALOG_NONE && status()==DIALOG_NONE);
    assert(open_dialog(param)==DIALOG_NOT_INITIALIZED);
    assert(result(output)==DIALOG_NOT_INITIALIZED);
    assert(close_dialog()==DIALOG_NOT_INITIALIZED);
    assert(terminate()==DIALOG_NOT_INITIALIZED);
    assert(status()==DIALOG_NONE);

    for (unsigned attempt=0;attempt<3;++attempt) {
        const int32_t initialized=initialize();
        assert(initialized==DIALOG_NOT_SUPPORTED && initialized!=DIALOG_BUSY);
        /* Reproduce the caller which only special-cases BUSY from Initialize
         * and consequently still attempts Open after another error. */
        assert(open_dialog(param)==DIALOG_NOT_INITIALIZED);
        assert(status()==DIALOG_NONE);
        assert(result(output)==DIALOG_NOT_INITIALIZED);
        assert(open_dialog(NULL)==DIALOG_NOT_INITIALIZED);
        assert(result(NULL)==DIALOG_NOT_INITIALIZED);
        assert(close_dialog()==DIALOG_NOT_INITIALIZED);
        assert(terminate()==DIALOG_NOT_INITIALIZED);
        assert(status()==DIALOG_NONE);
        assert(!memcmp(param,param_before,sizeof(param)));
        assert(!memcmp(output,output_before,sizeof(output)));
    }

    /* Rejection occurs before reading unknown parameter/result layouts.
     * In particular no large memset can overwrite a caller's result buffer. */
    const size_t page=(size_t)sysconf(_SC_PAGESIZE);
    void *inaccessible=mmap(NULL,page,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(inaccessible!=MAP_FAILED);
    assert(open_dialog(inaccessible)==DIALOG_NOT_INITIALIZED);
    assert(result(inaccessible)==DIALOG_NOT_INITIALIZED);
    assert(status()==DIALOG_NONE);
    assert(!munmap(inaccessible,page));
    puts("PASS: six Facebook NIDs, valid NONE polling before/after rejected init/open, explicit unavailable lifecycle and untouched opaque buffers");
    alarm(0);
    return 0;
}
