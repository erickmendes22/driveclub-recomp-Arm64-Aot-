/* cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -ffunction-sections -fdata-sections \
 *   -I. tests/test_runtime_live_streaming.c src/runtime_live_streaming.c src/runtime.c \
 *   -Wl,--gc-sections,--wrap=calloc,--wrap=free -pthread -o out/test-runtime-live-streaming
 * Allocator wrapping injects a real allocation failure; the service/resolver
 * and all returned status/errors are the production implementations. */
#include "../src/runtime.h"
#include <assert.h>
#include <stdbool.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

uintptr_t runtime_live_streaming_resolve(const char *name);

#define INVALID_PARAM   ((int32_t)UINT32_C(0x80a00002))
#define INVALID_STATUS  ((int32_t)UINT32_C(0x80a00003))
#define NOT_INITIALIZED ((int32_t)UINT32_C(0x80a00004))
#define OUT_OF_MEMORY   ((int32_t)UINT32_C(0x80a00006))
#define NOT_FOUND       ((int32_t)UINT32_C(0x80a00007))
#define NOT_SUPPORTED   ((int32_t)UINT32_C(0x80a00008))

static _Atomic unsigned fail_allocation,allocations,deallocations,live_allocations;
void *__real_calloc(size_t count,size_t size);
void __real_free(void *pointer);
void *__wrap_calloc(size_t count,size_t size) {
    assert(count==1 && size==0x4000);
    if (atomic_load(&fail_allocation)) return NULL;
    void *pointer=__real_calloc(count,size);
    if (pointer) {
        atomic_fetch_add(&allocations,1);
        assert(atomic_fetch_add(&live_allocations,1)==0);
    }
    return pointer;
}
void __wrap_free(void *pointer) {
    assert(pointer && atomic_fetch_sub(&live_allocations,1)==1);
    atomic_fetch_add(&deallocations,1);
    __real_free(pointer);
}

typedef int32_t (ABI *Initialize)(uint64_t);
typedef int32_t (ABI *Terminate)(void);
typedef int32_t (ABI *Output)(void *);
typedef int32_t (ABI *Toggle)(bool);
typedef int32_t (ABI *Post)(const char *);
static Initialize initialize;
static Terminate terminate_service;
static Output get_status,get_program;
static Toggle enable_live,permit_live,permit_recording;
static Post post_message;

static void bind_api(void) {
    initialize=(Initialize)runtime_live_streaming_resolve("kvYEw2lBndk#arbitrary#tags");
    terminate_service=(Terminate)runtime_live_streaming_resolve("9yK6Fk8mKOQ#arbitrary#tags");
    get_status=(Output)runtime_live_streaming_resolve("CoPMx369EqM#arbitrary#tags");
    get_program=(Output)runtime_live_streaming_resolve("OIIm19xu+NM#arbitrary#tags");
    enable_live=(Toggle)runtime_live_streaming_resolve("dWM80AX39o4#arbitrary#tags");
    permit_live=(Toggle)runtime_live_streaming_resolve("K0QxEbD7q+c#arbitrary#tags");
    permit_recording=(Toggle)runtime_live_streaming_resolve("-EHnU68gExU#arbitrary#tags");
    post_message=(Post)runtime_live_streaming_resolve("hggKhPySVgI#arbitrary#tags");
    assert(initialize && terminate_service && get_status && get_program);
    assert(enable_live && permit_live && permit_recording && post_message);
    assert(!runtime_live_streaming_resolve("unknown####"));
}
static void assert_inactive(const unsigned char *status) {
    uint32_t viewers;
    int32_t user;
    memcpy(&viewers,status+4,sizeof(viewers));
    memcpy(&user,status+8,sizeof(user));
    assert(status[0]==0 && viewers==0 && user==-1);
    for (unsigned i=0;i<72;++i)
        if (i<8 || i>=12) assert(status[i]==0);
}
static void assert_fill(const unsigned char *buffer,size_t size,unsigned char value) {
    for (size_t i=0;i<size;++i) assert(buffer[i]==value);
}
static void assert_not_initialized(void) {
    unsigned char output[128]; memset(output,0xa5,sizeof(output));
    assert(get_status(output)==NOT_INITIALIZED);
    assert(get_status(NULL)==NOT_INITIALIZED);
    assert(get_program(output)==NOT_INITIALIZED);
    assert(get_program(NULL)==NOT_INITIALIZED);
    assert(enable_live(true)==NOT_INITIALIZED && enable_live(false)==NOT_INITIALIZED);
    assert(permit_live(true)==NOT_INITIALIZED && permit_live(false)==NOT_INITIALIZED);
    assert(permit_recording(true)==NOT_INITIALIZED && permit_recording(false)==NOT_INITIALIZED);
    assert(post_message("not sent")==NOT_INITIALIZED && post_message(NULL)==NOT_INITIALIZED);
    assert(terminate_service()==NOT_INITIALIZED);
    assert_fill(output,sizeof(output),0xa5);
}

static void test_lifecycle_and_outputs(void) {
    assert_not_initialized();
    /* These are explicitly unsupported facade sizes, not claimed PS4 rules.
     * The high bits prove that Initialize receives a 64-bit scalar size. */
    const uint64_t other_sizes[]={0,1,0x3fff,0x4001,0x8000,UINT64_C(0x100004000),UINT64_MAX};
    for (unsigned i=0;i<sizeof(other_sizes)/sizeof(*other_sizes);++i)
        assert(initialize(other_sizes[i])==NOT_SUPPORTED);
    assert(!allocations && !live_allocations);
    fail_allocation=1;
    assert(initialize(0x4000)==OUT_OF_MEMORY);
    fail_allocation=0;
    assert_not_initialized();
    assert(!initialize(0x4000));
    assert(allocations==1 && live_allocations==1);
    assert(initialize(0x4000)==INVALID_STATUS);
    assert(initialize(UINT64_C(0x100004000))==NOT_SUPPORTED);
    assert(allocations==1);

    /* Exact status-v1 footprint, including zeroed reserved bytes, at an
     * intentionally unaligned address. No output is left indeterminate. */
    unsigned char guarded[17+72+19]; memset(guarded,0xa5,sizeof(guarded));
    assert(!get_status(guarded+17));
    assert_inactive(guarded+17);
    assert_fill(guarded,17,0xa5);
    assert_fill(guarded+17+72,19,0xa5);
    const size_t page=(size_t)sysconf(_SC_PAGESIZE);
    unsigned char *pages=mmap(NULL,2*page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(pages!=MAP_FAILED && !mprotect(pages+page,page,PROT_NONE));
    assert(!get_status(pages+page-72));
    assert_inactive(pages+page-72);
    assert(!munmap(pages,2*page));

    assert(get_status(NULL)==INVALID_PARAM);
    assert(get_program(NULL)==INVALID_PARAM);
    unsigned char program[80]; memset(program,0x5a,sizeof(program));
    assert(get_program(program)==NOT_FOUND);
    assert_fill(program,sizeof(program),0x5a);
    assert(post_message(NULL)==INVALID_PARAM);
    const char message[]="offline contract test; never published";
    assert(post_message(message)==NOT_SUPPORTED);
    assert(!strcmp(message,"offline contract test; never published"));
    assert(enable_live(true)==NOT_SUPPORTED && enable_live(false)==NOT_SUPPORTED);
    assert(permit_live(true)==NOT_SUPPORTED && permit_live(false)==NOT_SUPPORTED);
    assert(permit_recording(true)==NOT_SUPPORTED && permit_recording(false)==NOT_SUPPORTED);
    assert(!get_status(guarded+17));
    assert_inactive(guarded+17);
    assert(!terminate_service());
    assert(!live_allocations && deallocations==1);
    assert_not_initialized();
    assert(!initialize(0x4000) && !get_status(guarded+17));
    assert_inactive(guarded+17);
    assert(!terminate_service());
    assert(allocations==2 && deallocations==2 && !live_allocations);
    puts("PASS: eight scoped NIDs, 64-bit heap argument, real allocation failure/cleanup, lifecycle, exact inactive status and honest unavailable operations");
}

enum { WORKERS=8 };
static pthread_barrier_t start_barrier;
static int finish_phase;
static void *concurrent_lifecycle(void *result) {
    int barrier_result=pthread_barrier_wait(&start_barrier);
    assert(barrier_result==0 || barrier_result==PTHREAD_BARRIER_SERIAL_THREAD);
    *(int32_t *)result=finish_phase ? terminate_service() : initialize(0x4000);
    return NULL;
}
static void lifecycle_phase(int finish) {
    pthread_t workers[WORKERS]; int32_t results[WORKERS];
    finish_phase=finish;
    assert(!pthread_barrier_init(&start_barrier,NULL,WORKERS));
    for (unsigned i=0;i<WORKERS;++i)
        assert(!pthread_create(&workers[i],NULL,concurrent_lifecycle,&results[i]));
    unsigned successes=0;
    for (unsigned i=0;i<WORKERS;++i) {
        assert(!pthread_join(workers[i],NULL));
        if (!results[i]) ++successes;
        else assert(results[i]==(finish ? NOT_INITIALIZED : INVALID_STATUS));
    }
    assert(successes==1);
    assert(!pthread_barrier_destroy(&start_barrier));
}
static void test_concurrent_lifecycle(void) {
    for (unsigned i=0;i<3;++i) {
        lifecycle_phase(0);
        unsigned char status[72]; memset(status,0x7f,sizeof(status));
        assert(!get_status(status)); assert_inactive(status);
        assert(live_allocations==1);
        lifecycle_phase(1);
        assert_not_initialized();
        assert(!live_allocations && allocations==deallocations);
    }
    puts("PASS: concurrent initialization/termination elect exactly one owner and release the heap once");
}
int main(void) {
    alarm(10);
    bind_api();
    test_lifecycle_and_outputs();
    test_concurrent_lifecycle();
    alarm(0);
    return 0;
}
