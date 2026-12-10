/* Regression for the 0.40 strict AOT miss in the file-stream destructor.
 * Test the real runtime installer and callbacks with a synthetic guest image. */
#define DRIVECLUB_ANDROID_AOT 1
#include "../src/runtime_exit.c"
#include <assert.h>
#include <stdlib.h>

uintptr_t runtime_image_base;
uint64_t runtime_image_size;
__thread sigjmp_buf *runtime_fault_recover;
static GuestHookEx stream_hook, webapi_hook;
static bool reject_webapi;
static unsigned calls;
static uintptr_t expected_manager;

int guest_cpu_has_hook_slot(uintptr_t address) {
    return address==runtime_image_base+0xea24d0 || address==runtime_image_base+0x7d6e7b;
}
int guest_cpu_hook_slot(uintptr_t address, size_t size, GuestHookEx hook, void *context) {
    assert(!context);
    if (address==runtime_image_base+0xea24d0 && size==1) { stream_hook=hook; return 1; }
    if (address==runtime_image_base+0x7d6e7b && size==5 && !reject_webapi) { webapi_hook=hook; return 1; }
    return 0;
}
void guest_cpu_hook_slot_clear(uintptr_t address) {
    assert(address==runtime_image_base+0xea24d0);
    stream_hook=NULL;
}
uint64_t guest_cpu_call(uintptr_t address,unsigned count,const uint64_t *args) {
    assert(address==runtime_image_base+0x7d6810 && count==1 && *args==expected_manager);
    ++calls;
    return 0x1234567800000000ull;
}
int main(void) {
    const size_t bytes=0x18a0000;
    unsigned char *image=calloc(1,bytes),*original=malloc(bytes);
    assert(image && original);
    runtime_image_base=(uintptr_t)image;
    runtime_image_size=bytes;
    const unsigned char predicate[]={0x48,0x8d,0x05,0xcd,0x7c,0x05,0x01,0x8b,0x00,0x83,0xf8,0x02,0x74,0x05,
        0x83,0xf8,0x04,0x75,0x03,0xb0,0x01,0xc3,0x83,0xf8,0x05,0x0f,0x94,0xc0,0xc3};
    const unsigned char prologue[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x68};
    const unsigned char connection1[]={0x48,0x8b,0x43,0x28,0x48,0x83,0xf8,0xff,0x74,0x3a};
    const unsigned char connection2[]={0x48,0x8b,0x43,0x38,0x48,0x83,0xf8,0xff,0x74,0x3a};
    const unsigned char webapi[]={0x4c,0x89,0xff,0xe8,0xa8,0x05,0,0,0x4c,0x89,0xff,0xe8,0x90,0xf9,0xff,0xff};
    memcpy(image+0x5008f0,predicate,sizeof(predicate));
    memcpy(image+0xea24d0,prologue,sizeof(prologue));
    memcpy(image+0xea24f3,connection1,sizeof(connection1));
    memcpy(image+0xea2537,connection2,sizeof(connection2));
    memcpy(image+0x7d6e70,webapi,sizeof(webapi));
    memcpy(original,image,bytes);
    reject_webapi=true;
    runtime_exit_initialize();
    assert(!stream_hook && !webapi_hook && !shutdown_retry_ready);
    assert(!memcmp(image,original,bytes));
    reject_webapi=false;
    runtime_exit_initialize();
    assert(stream_hook && webapi_hook && shutdown_retry_ready);
    assert(!memcmp(image,original,bytes));
    uintptr_t object[8]={0}, dead_owner[4]={0}, live_owner[4]={0}, live_table[7]={0};
    live_table[6]=1;
    live_owner[3]=(uintptr_t)live_table;
    object[4]=(uintptr_t)dead_owner; object[5]=4;
    object[6]=(uintptr_t)live_owner; object[7]=7;
    GuestRegsEx regs={0}; regs.gpr[GUEST_RDI]=(uintptr_t)object;
    assert(stream_hook(NULL,&regs)==GUEST_HOOK_CONTINUE && object[4] && object[5]==4);
    atomic_store(&quit_dispatched,true);
    assert(stream_hook(NULL,&regs)==GUEST_HOOK_CONTINUE);
    assert(!object[4] && object[5]==UINTPTR_MAX && object[6] && object[7]==7);
    unsigned char manager[64]={0}; expected_manager=(uintptr_t)manager;
    regs.gpr[GUEST_R15]=expected_manager;
    assert(webapi_hook(NULL,&regs)==GUEST_HOOK_JUMP && calls==1);
    assert(regs.rip==runtime_image_base+0x7d6e80 && regs.gpr[GUEST_RAX]==0x1234567800000000ull);
    manager[0x21]=1;
    assert(webapi_hook(NULL,&regs)==GUEST_HOOK_JUMP && calls==1 && regs.gpr[GUEST_RAX]==1);
    assert(!memcmp(image,original,bytes));
    free(original);free(image);
    puts("PASS: AOT shutdown hooks preserve guest bytes and the original destructor, and honor WebAPI stop");
    return 0;
}
