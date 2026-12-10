// Native x86-64 shutdown regression, independent of the Android CPU backend.
#include "../src/guest_cpu.h"
#include "../src/runtime_exit.h"
extern "C" {
#include "../src/runtime.h"
uintptr_t runtime_image_base;
uint64_t runtime_image_size;
int runtime_savedata_busy(void) { return 0; }
uintptr_t runtime_lookup(const RuntimeExport* table, size_t count, const char* name) {
    for (size_t i = 0; i < count; ++i)
        if (!__builtin_strcmp(table[i].name, name)) return reinterpret_cast<uintptr_t>(table[i].function);
    return 0;
}
}
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <sys/mman.h>
#include <unistd.h>

static uint64_t guest_bridge_calls;
extern "C" uint64_t __real_guest_cpu_call(uintptr_t, unsigned, const uint64_t*);
extern "C" uint64_t __wrap_guest_cpu_call(uintptr_t address, unsigned count, const uint64_t* args) {
    ++guest_bridge_calls;
    return __real_guest_cpu_call(address, count, args);
}
namespace {
bool expect(const char* name, uint64_t actual, uint64_t expected) {
    if (actual == expected) {
        std::printf("PASS: %s\n", name);
        return true;
    }
    std::fprintf(stderr, "FAIL: %s: got %#llx, expected %#llx\n", name,
                 static_cast<unsigned long long>(actual), static_cast<unsigned long long>(expected));
    return false;
}

bool test_exit_guest_bridges() {
    // Only signatures checked by the production installer and small, synthetic
    // x86 functions are present. No game asset or executable is required.
    constexpr size_t image_size = 26 * 1024 * 1024;
    auto* image = static_cast<unsigned char*>(runtime_low_map(image_size, PROT_READ | PROT_WRITE));
    if (!image) return false;
    runtime_image_base = reinterpret_cast<uintptr_t>(image);
    runtime_image_size = image_size;
    constexpr size_t predicate_offset = 0x5008f0, region_offset = 0x15585c4;
    constexpr size_t destructor_offset = 0xea24d0, webapi_offset = 0x7d6e70;
    const unsigned char predicate[] = {
        0x48,0x8d,0x05,0xcd,0x7c,0x05,0x01,0x8b,0x00,0x83,0xf8,0x02,0x74,0x05,
        0x83,0xf8,0x04,0x75,0x03,0xb0,0x01,0xc3,0x83,0xf8,0x05,0x0f,0x94,0xc0,0xc3};
    const unsigned char prologue[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,
        0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x68};
    const unsigned char first_connection[] = {0x48,0x8b,0x43,0x28,0x48,0x83,0xf8,0xff,0x74,0x3a};
    const unsigned char second_connection[] = {0x48,0x8b,0x43,0x38,0x48,0x83,0xf8,0xff,0x74,0x3a};
    // Increment the supplied counter, then undo the complete original prologue.
    const unsigned char destructor_body[] = {0x48,0xff,0x07,0x48,0x83,0xc4,0x68,0x5b,
        0x41,0x5c,0x41,0x5d,0x41,0x5e,0x41,0x5f,0x5d,0xc3};
    const unsigned char webapi[] = {0x4c,0x89,0xff,0xe8,0xa8,0x05,0,0,
        0x4c,0x89,0xff,0xe8,0x90,0xf9,0xff,0xff,0xc3};
    const unsigned char cleanup[] = {0xff,0x07,0xc3}; // inc dword [rdi]; ret
    const unsigned char retry[] = {0xff,0x47,0x04,0xb8,0x01,0x00,0x00,0x00,0xc3};
    unsigned char webapi_caller[] = {0x41,0x57,0x48,0x83,0xec,0x08,0x49,0x89,0xff,
        0xe8,0,0,0,0,0x48,0x83,0xc4,0x08,0x41,0x5f,0xc3};
    const int32_t call_displacement = static_cast<int32_t>(webapi_offset - (0x1000 + 14));
    std::memcpy(webapi_caller + 10, &call_displacement, sizeof(call_displacement));
    std::memcpy(image + predicate_offset, predicate, sizeof(predicate));
    std::memcpy(image + destructor_offset, prologue, sizeof(prologue));
    std::memcpy(image + destructor_offset + sizeof(prologue), destructor_body, sizeof(destructor_body));
    std::memcpy(image + 0xea24f3, first_connection, sizeof(first_connection));
    std::memcpy(image + 0xea2537, second_connection, sizeof(second_connection));
    std::memcpy(image + webapi_offset, webapi, sizeof(webapi));
    std::memcpy(image + 0x7d7420, cleanup, sizeof(cleanup));
    std::memcpy(image + 0x7d6810, retry, sizeof(retry));
    std::memcpy(image + 0x1000, webapi_caller, sizeof(webapi_caller));
    if (mprotect(image, image_size, PROT_READ | PROT_WRITE | PROT_EXEC)) return false;
    guest_cpu_code(runtime_image_base, image_size);
    auto* counter = reinterpret_cast<uint64_t*>(image + 0x10000);
    const uint64_t object = reinterpret_cast<uintptr_t>(counter);
    // Run the original guest body before installing hooks. Invalidation is required
    // for the subsequent call to visit close_stream and its guest trampoline.
    guest_cpu_call(runtime_image_base + destructor_offset, 1, &object);
    if (!expect("unpatched synthetic stream destructor", *counter, 1)) return false;
    runtime_exit_initialize();
    if (!expect("stream shutdown hook installed", image[destructor_offset], 0x48)
            || !expect("WebAPI shutdown hook installed", image[webapi_offset + 3], 0x48)) return false;
    const uint64_t bridge_before = guest_bridge_calls;
    guest_cpu_call(runtime_image_base + destructor_offset, 1, &object);
    if (!expect("stream destructor preserves original body", *counter, 2)
            || !expect("stream shutdown re-enters guest CPU after invalidation",
                guest_bridge_calls - bridge_before, 2)) return false;
    struct RegionCase { uint32_t region, button; };
    for (const auto& item : {RegionCase{2,0x2000}, RegionCase{4,0x2000},
                            RegionCase{5,0x2000}, RegionCase{0x100,0x4000}}) {
        std::memcpy(image + region_offset, &item.region, sizeof(item.region));
        runtime_exit_tick();
        if (!expect("regional confirm predicate uses guest CPU and AL result",
                runtime_exit_confirm_button(), item.button)) return false;
    }
    auto* manager = image + 0x11000;
    const uint64_t manager_argument = reinterpret_cast<uintptr_t>(manager);
    auto* counts = reinterpret_cast<uint32_t*>(manager);
    if (!expect("WebAPI retry calls guest cleanup and initialization",
                guest_cpu_call(runtime_image_base + 0x1000, 1, &manager_argument) & 0xff, 1)
            || !expect("WebAPI cleanup count before stop", counts[0], 1)
            || !expect("WebAPI initialization count before stop", counts[1], 1)) return false;
    manager[0x21] = 1;
    if (!expect("WebAPI stop request leaves retry loop",
                guest_cpu_call(runtime_image_base + 0x1000, 1, &manager_argument) & 0xff, 1)
            || !expect("WebAPI cleanup retained on stop", counts[0], 2)
            || !expect("WebAPI initialization skipped on stop", counts[1], 1)) return false;
    guest_cpu_code_changed(runtime_image_base, image_size);
    runtime_image_base = runtime_image_size = 0;
    return munmap(image, image_size) == 0;
}
 } // namespace
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    guest_cpu_init(runtime_low_map);
    return test_exit_guest_bridges() ? 0 : 8;
}
