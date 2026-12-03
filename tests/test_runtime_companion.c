/* cc -D_GNU_SOURCE -std=c11 -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
 *   -I. tests/test_runtime_companion.c src/runtime_companion.c src/runtime.c \
 *   -Wl,--gc-sections -pthread -o out/test-runtime-companion */
#include "../src/runtime.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

uintptr_t runtime_companion_resolve(const char *name);
typedef int32_t (ABI *Initialize)(const void *);
typedef int32_t (ABI *Operation)(void);
typedef int32_t (ABI *Register)(uintptr_t,void *);
typedef int32_t (ABI *GetEvent)(void *);
static unsigned callbacks;
static ABI int32_t callback(int32_t user,const void *request,void *response,void *arg) {
    (void)user; (void)request; (void)response; (void)arg;
    ++callbacks;
    return 0;
}

int main(void) {
    Initialize initialize=(Initialize)runtime_companion_resolve("OA6FbORefbo#test#tags");
    Register register_request=(Register)runtime_companion_resolve("-0c9TCTwnGs#test#tags");
    GetEvent get_event=(GetEvent)runtime_companion_resolve("Vku4big+IYM#test#tags");
    const char *operations[]={"xweOi2QT-BE","k7F0FcDM-Xc","0SCgzfVQHpo","+-du9tWgE9s"};
    const int32_t invalid=(int32_t)UINT32_C(0x80e40004);
    const int32_t not_initialized=(int32_t)UINT32_C(0x80e40006);
    const int32_t unavailable=(int32_t)UINT32_C(0x80e4000d);
    assert(initialize && register_request && get_event);
    assert(!runtime_companion_resolve("unknown####"));
    struct { uint64_t before; unsigned char bytes[264]; uint64_t after; } event,original;
    unsigned char options[104],original_options[104];
    memset(&event,0xa5,sizeof(event)); memcpy(&original,&event,sizeof(event));
    memset(options,0x3c,sizeof(options)); memcpy(original_options,options,sizeof(options));

    for (unsigned pass=0;pass<3;++pass) {
        assert(initialize(NULL)==invalid);
        assert(initialize(options)==unavailable);
        // Without a backend, even an inaccessible option address is never
        // dereferenced or accepted as an initialized server.
        assert(initialize((const void *)(uintptr_t)1)==unavailable);
        assert(!memcmp(options,original_options,sizeof(options)));
        assert(register_request((uintptr_t)callback,event.bytes)==not_initialized);
        assert(register_request(0,NULL)==not_initialized);
        assert(get_event(event.bytes)==not_initialized);
        assert(get_event(NULL)==not_initialized);
        assert(get_event((void *)(uintptr_t)1)==not_initialized);
        for (unsigned i=0;i<sizeof(operations)/sizeof(*operations);++i) {
            Operation op=(Operation)runtime_companion_resolve(operations[i]);
            assert(op && op()==not_initialized);
        }
        assert(!callbacks && !memcmp(&event,&original,sizeof(event)));
    }
    puts("PASS: Companion initialization fails explicitly; polling/cleanup remain uninitialized, callbacks never execute and buffers stay untouched");
    return 0;
}
