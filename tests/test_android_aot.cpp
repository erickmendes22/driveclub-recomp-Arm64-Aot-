// Test the AOT runtime from the APK with a deliberately small ABI-v2 unit library.
// The units below stand in for compiler output: no JIT and no game files.
#include "../cpu/aot/guest_state.h"
#include "../src/guest_cpu.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

namespace {
constexpr unsigned char guest_code[] = {0x48, 0x89, 0xf8, 0x48, 0x01, 0xf0, 0xc3};
[[maybe_unused]] constexpr uint64_t hash_code() {
    uint64_t h = 1469598103934665603ull;
    for (auto b : guest_code) {
        h ^= b == 0x65 ? 0x64 : b;
        h *= 1099511628211ull;
    }
    return h;
}
#ifdef DRIVECLUB_AOT_TEST_UNIT
void add(GuestState* s) {
    s->gregs[bbaot::RAX] = s->gregs[bbaot::RDI] + s->gregs[bbaot::RSI];
    s->rip = *reinterpret_cast<uint64_t*>(s->gregs[bbaot::RSP]);
    s->gregs[bbaot::RSP] += 8;
}
struct UnitEntry { uint64_t vaddr; void (*fn)(GuestState*); };
#else
extern "C" void* runtime_low_map(size_t, int);
uint64_t host_add(uint64_t a, uint64_t b) { return a + b + 1; }
uint64_t host_reentry(uint64_t entry) {
    const uint64_t args[] = {17, 25};
    return guest_cpu_call(entry, 2, args) + 1;
}
#endif
}
#ifdef DRIVECLUB_AOT_TEST_UNIT
extern "C" {
extern const uint32_t bbr_abi_version = 2;
extern const uint64_t bbr_unit_count = 1;
extern const UnitEntry bbr_units[] = {{0, add}};
extern const uint64_t bbr_unit_hash[] = {hash_code()};
extern const uint8_t bbr_unit_extra[] = {0};
extern const uint64_t bbr_text_end = sizeof(guest_code);
uint64_t bbr_image_base = 0;
extern const uint64_t bbr_image_hash = 0;
extern const uint64_t bbr_abi_flags = 0;
}
#else
int main(int argc, char** argv) {
    if (argc != 2 || setenv("BB_AOT", argv[1], 1) != 0) return 1;
    unsetenv("BB_AOT_ELF");
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    void* image = runtime_low_map(page, PROT_READ | PROT_WRITE);
    if (!image) return 2;
    std::memcpy(image, guest_code, sizeof(guest_code));
    // No executable guest mapping is necessary: only native units can execute.
    guest_cpu_init(runtime_low_map);
    const uintptr_t base = reinterpret_cast<uintptr_t>(image);
    guest_cpu_code(base, page);
    const uint64_t args[] = {17, 25};
    if (guest_cpu_call(base, 2, args) != 42) return 3;
    const auto thunk = guest_cpu_host_function(reinterpret_cast<void*>(host_add));
    if (guest_cpu_call(thunk, 2, args) != 43) return 4;
    const auto nested = guest_cpu_host_function(reinterpret_cast<void*>(host_reentry));
    const uint64_t entry = base;
    if (guest_cpu_call(nested, 1, &entry) != 43) return 5;
    uint64_t worker_result = 0;
    std::thread worker([&] {
        worker_result = guest_cpu_call(nested, 1, &entry);
        guest_cpu_thread_end();
    });
    worker.join();
    if (worker_result != 43 || guest_cpu_call(base, 2, args) != 42) return 6;
    guest_cpu_thread_end();
    munmap(image, page);
    std::puts("PASS: AOT dispatch, ARM64 host bridge, nested guest calls and thread isolation");
    return 0;
}
#endif
