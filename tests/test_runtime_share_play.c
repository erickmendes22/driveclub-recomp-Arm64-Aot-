/* cc -D_GNU_SOURCE -std=c11 -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
 *   -I. tests/test_runtime_share_play.c src/runtime_share_play.c src/runtime.c \
 *   -Wl,--gc-sections,--wrap=calloc,--wrap=free -pthread -o out/test-runtime-share-play */
#include "../src/runtime.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uintptr_t runtime_share_play_resolve(const char *name);
typedef int32_t (ABI *Initialize)(void *,size_t);
typedef int32_t (ABI *Terminate)(void);
typedef int32_t (ABI *GetInfo)(void *);
static Initialize initialize;
static Terminate terminate;
static GetInfo get_info;
static unsigned char work_memory[0x1800];
static const int32_t invalid=(int32_t)UINT32_C(0x810e0001);
static const int32_t out_of_memory=(int32_t)UINT32_C(0x810e0002);
static const int32_t already=(int32_t)UINT32_C(0x810e0003);
static const int32_t not_initialized=(int32_t)UINT32_C(0x810e0004);
static _Atomic unsigned fail_allocation,allocations,deallocations,live_allocations;
void *__real_calloc(size_t count,size_t size);
void __real_free(void *pointer);
void *__wrap_calloc(size_t count,size_t size) {
    assert(count==1 && size==0x1800);
    if (atomic_load(&fail_allocation)) return NULL;
    void *pointer=__real_calloc(count,size);
    if (pointer) {
        atomic_fetch_add(&allocations,1);
        assert(atomic_fetch_add(&live_allocations,1)==0);
    }
    return pointer;
}
void __wrap_free(void *pointer) {
    if (pointer) {
        assert(atomic_fetch_sub(&live_allocations,1)==1);
        atomic_fetch_add(&deallocations,1);
    }
    __real_free(pointer);
}

static void check_dormant(void) {
    _Alignas(uint64_t) unsigned char output[17+56+19];
    unsigned char *info=output+17;
    assert((uintptr_t)info%_Alignof(int32_t)!=0);
    memset(output,0xa5,sizeof(output));
    assert(!get_info(info));
    for (size_t i=0;i<17;++i) assert(output[i]==0xa5);
    for (size_t i=0;i<56;++i) assert(!info[i]);
    for (size_t i=17+56;i<sizeof(output);++i) assert(output[i]==0xa5);
    int32_t status=123;
    memcpy(&status,info,sizeof(status));
    assert(status==0 && status!=2); /* Dormant, never a fabricated active session. */
}

static void *initialize_worker(void *out) {
    *(int32_t *)out=initialize(work_memory,sizeof(work_memory));
    return NULL;
}

int main(void) {
    initialize=(Initialize)runtime_share_play_resolve("isruqthpYcw#test#tags");
    terminate=(Terminate)runtime_share_play_resolve("UaLjloJinow#test#tags");
    get_info=(GetInfo)runtime_share_play_resolve("OOrLKB0bSDs#test#tags");
    assert(initialize && terminate && get_info);
    assert(!runtime_share_play_resolve("unknown####"));
    unsigned char output[64],original[64];
    memset(output,0xcc,sizeof(output)); memcpy(original,output,sizeof(output));
    assert(get_info(output)==not_initialized && !memcmp(output,original,sizeof(output)));
    assert(get_info(NULL)==not_initialized && terminate()==not_initialized);
    fail_allocation=1;
    assert(initialize(NULL,0)==out_of_memory);
    fail_allocation=0;
    assert(get_info(output)==not_initialized && !memcmp(output,original,sizeof(output)));
    assert(!allocations && !live_allocations);
    assert(initialize(work_memory,0)==invalid);
    assert(initialize(work_memory,sizeof(work_memory)-1)==invalid);
    memset(work_memory,0x5a,sizeof(work_memory));
    assert(!initialize(work_memory,sizeof(work_memory)));
    assert(initialize(work_memory,0)==already);
    assert(initialize(NULL,0)==already);
    assert(get_info(NULL)==invalid);
    check_dormant(); check_dormant();
    assert(!terminate() && terminate()==not_initialized);
    assert(!allocations && !deallocations); /* The caller-owned heap was not freed. */
    assert(get_info(output)==not_initialized && !memcmp(output,original,sizeof(output)));
    for (size_t i=0;i<sizeof(work_memory);++i) assert(work_memory[i]==0x5a);

    // The optional internal work area has its own lifetime; size is ignored
    // when no caller-owned buffer was supplied.
    assert(!initialize(NULL,0)); check_dormant(); assert(!terminate());
    assert(!initialize(NULL,SIZE_MAX)); check_dormant(); assert(!terminate());
    assert(allocations==2 && deallocations==2 && !live_allocations);

    pthread_t threads[8]; int32_t results[8]; unsigned successful=0;
    for (unsigned i=0;i<8;++i) assert(!pthread_create(&threads[i],NULL,initialize_worker,&results[i]));
    for (unsigned i=0;i<8;++i) {
        assert(!pthread_join(threads[i],NULL));
        assert(results[i]==0 || results[i]==already);
        successful+=results[i]==0;
    }
    assert(successful==1); check_dormant(); assert(!terminate());
    assert(allocations==2 && deallocations==2 && !live_allocations);
    puts("PASS: Share Play lifecycle, real OOM/heap ownership, dormant 56-byte output, error preservation and concurrent initialization");
    return 0;
}
