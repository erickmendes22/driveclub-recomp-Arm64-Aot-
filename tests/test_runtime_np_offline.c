/* cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -ffunction-sections -fdata-sections \
 *   -I. tests/test_runtime_np_offline.c src/runtime_np_offline.c src/runtime.c \
 *   -Wl,--gc-sections -pthread -o out/test-runtime-np-offline
 * These tests use the production resolver and exports. No successful network,
 * identity, handle or callback implementation is substituted. */
#include "../src/runtime.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

uintptr_t runtime_np_offline_resolve(const char *name);

#define CONTEXT_NOT_FOUND ((int32_t)UINT32_C(0x80552b03))
#define NOT_SIGNED_IN     ((int32_t)UINT32_C(0x80552b04))
#define NO_LOGIN          ((int32_t)UINT32_C(0x80550705))
#define INVALID_ARGUMENT  ((int32_t)UINT32_C(0x80020016))
#define UNAVAILABLE       ((int32_t)UINT32_C(0x8002004e))

typedef int32_t (ABI *Initialize)(uint64_t,const void *);
typedef int32_t (ABI *CreateHandle)(int32_t);
typedef int32_t (ABI *DeleteHandle)(int32_t,int32_t);
typedef int32_t (ABI *Prepare)(int32_t,int32_t,const void *,uintptr_t,void *);
typedef int32_t (ABI *Send)(int32_t,const void *,const void *,const void *);
typedef int32_t (ABI *CreateRequest)(int32_t);
typedef int32_t (ABI *GetIdentity)(void *);
static unsigned callback_count;
static void ABI callback_must_not_run(void) { ++callback_count; }

static void assert_fill(const unsigned char *buffer,size_t size,unsigned char value) {
    for (size_t i=0;i<size;++i) assert(buffer[i]==value);
}
static void test_message_and_lookup(void) {
    Initialize initialize=(Initialize)runtime_np_offline_resolve("GFhVUpRmbHE#arbitrary#tags");
    CreateHandle create=(CreateHandle)runtime_np_offline_resolve("s4UEa5iBJdc#arbitrary#tags");
    DeleteHandle remove=(DeleteHandle)runtime_np_offline_resolve("+anuSx2avHQ#arbitrary#tags");
    Prepare prepare=(Prepare)runtime_np_offline_resolve("Vh1bhUG6mSs#arbitrary#tags");
    Send send=(Send)runtime_np_offline_resolve("ON7Sf5XEMmI#arbitrary#tags");
    CreateRequest create_request=(CreateRequest)runtime_np_offline_resolve("iQr9UxPHUFs#arbitrary#tags");
    assert(initialize && create && remove && prepare && send && create_request);
    assert(!runtime_np_offline_resolve("unknown####"));

    unsigned char options[64],to[24],from[24],message[136],userdata[16];
    memset(options,0x11,sizeof(options)); memset(to,0x22,sizeof(to));
    memset(from,0x33,sizeof(from)); memset(message,0x44,sizeof(message));
    memset(userdata,0x55,sizeof(userdata));
    const uintptr_t callback=(uintptr_t)callback_must_not_run;
    const int32_t contexts[]={-1,0,1,INT32_MIN,INT32_MAX,NOT_SIGNED_IN};
    for (unsigned phase=0;phase<2;++phase) {
        if (phase) {
            /* The observed worker's error branch receives a negative result
             * and must not proceed to any prepared/online state. */
            const int32_t context=initialize(UINT64_C(0x4000),NULL);
            assert(context==NOT_SIGNED_IN && context<0);
            assert(initialize(UINT64_C(0x4000),NULL)==NOT_SIGNED_IN);
            assert(initialize(UINT64_C(0x4000),options)==NOT_SIGNED_IN);
        }
        for (unsigned i=0;i<sizeof(contexts)/sizeof(*contexts);++i) {
            assert(create(contexts[i])==CONTEXT_NOT_FOUND);
            assert(remove(contexts[i],0)==CONTEXT_NOT_FOUND);
            assert(remove(contexts[i],INT32_MAX)==CONTEXT_NOT_FOUND);
            assert(prepare(contexts[i],0,NULL,callback,userdata)==CONTEXT_NOT_FOUND);
            assert(send(contexts[i],to,from,message)==CONTEXT_NOT_FOUND);
            assert(create_request(contexts[i])==NO_LOGIN);
        }
    }
    assert(!callback_count);
    assert_fill(options,sizeof(options),0x11);
    assert_fill(to,sizeof(to),0x22);
    assert_fill(from,sizeof(from),0x33);
    assert_fill(message,sizeof(message),0x44);
    assert_fill(userdata,sizeof(userdata),0x55);

    /* No context exists, so opaque SDK/callback/payload memory is not read
     * merely to reject an operation. A guard page catches accidental access. */
    const size_t page=(size_t)sysconf(_SC_PAGESIZE);
    void *unreadable=mmap(NULL,page,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(unreadable!=MAP_FAILED);
    assert(initialize(UINT64_C(0x100004000),unreadable)==NOT_SIGNED_IN);
    assert(prepare(1,1,unreadable,(uintptr_t)unreadable,unreadable)==CONTEXT_NOT_FOUND);
    assert(send(1,unreadable,unreadable,unreadable)==CONTEXT_NOT_FOUND);
    assert(!munmap(unreadable,page));
    assert(prepare(1,1,NULL,0,NULL)==CONTEXT_NOT_FOUND);
    assert(send(1,NULL,NULL,NULL)==CONTEXT_NOT_FOUND);
    assert(!callback_count);
    puts("PASS: six NP exports, legacy Prepare/Send argument shapes, explicit signed-out errors, no usable IDs, no callback or payload access");
}
static void test_unavailable_identity(void) {
    GetIdentity get=(GetIdentity)runtime_np_offline_resolve("DLORcroUqbc#arbitrary#tags");
    assert(get && get(NULL)==INVALID_ARGUMENT);
    unsigned char guarded[16+16+16]; memset(guarded,0xa5,sizeof(guarded));
    assert(get(guarded+16)==UNAVAILABLE);
    assert_fill(guarded,sizeof(guarded),0xa5);
    /* The title's zero-initialized output must remain zero on failure too. */
    memset(guarded+16,0,16);
    assert(get(guarded+16)==UNAVAILABLE);
    assert_fill(guarded,16,0xa5); assert_fill(guarded+16,16,0);
    assert_fill(guarded+32,16,0xa5);
    const size_t page=(size_t)sysconf(_SC_PAGESIZE);
    void *unreadable=mmap(NULL,page,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(unreadable!=MAP_FAILED);
    assert(get(unreadable)==UNAVAILABLE);
    assert(!munmap(unreadable,page));
    puts("PASS: OpenPsId null error and unavailable console identity preserve all caller memory without manufacturing an ID");
}
int main(void) {
    alarm(10);
    test_message_and_lookup();
    test_unavailable_identity();
    alarm(0);
    return 0;
}
