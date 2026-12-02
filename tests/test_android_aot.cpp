// Test the AOT runtime from the APK with a deliberately small ABI-v2 unit library.
// The units below stand in for compiler output: no JIT and no game files.
#include "../cpu/aot/guest_state.h"
#include "../src/guest_cpu.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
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
void* low_map(size_t size, int prot) {
    void* p = mmap(reinterpret_cast<void*>(0x3000000000ull), size, prot,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return nullptr;
    if (reinterpret_cast<uintptr_t>(p) >= (1ull << 39) ||
        size > (1ull << 39) - reinterpret_cast<uintptr_t>(p)) {
        munmap(p, size);
        return nullptr;
    }
    return p;
}
uint64_t host_add(uint64_t a, uint64_t b) { return a + b + 1; }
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
    void* image = low_map(page, PROT_READ | PROT_WRITE);
    if (!image) return 2;
    std::memcpy(image, guest_code, sizeof(guest_code));
    // No executable guest mapping is necessary: only native units can execute.
    guest_cpu_init(low_map);
    const uintptr_t base = reinterpret_cast<uintptr_t>(image);
    guest_cpu_code(base, page);
    const uint64_t args[] = {17, 25};
    if (guest_cpu_call(base, 2, args) != 42) return 3;
    const auto thunk = guest_cpu_host_function(reinterpret_cast<void*>(host_add));
    if (guest_cpu_call(thunk, 2, args) != 43) return 4;
    guest_cpu_thread_end();
    munmap(image, page);
    std::puts("PASS: packaged AOT unit dispatch, x86-64 guest registers, ARM64 host bridge and thread cleanup");
    return 0;
}
#endif
