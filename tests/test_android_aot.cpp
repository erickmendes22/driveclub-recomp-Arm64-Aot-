// Test the AOT runtime from the APK with a deliberately small ABI-v2 unit library.
// The units below stand in for compiler output: no JIT and no game files.
#include "../cpu/aot/guest_state.h"
#include "../src/guest_cpu.h"
#include <bit>
#include <array>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

namespace {
constexpr unsigned char guest_code[] = {0x48, 0x89, 0xf8, 0x48, 0x01, 0xf0, 0xc3};
constexpr unsigned char guest_return_test[] = {0xc3};
[[maybe_unused]] constexpr uint64_t hash_code(const auto& code) {
    uint64_t h = 1469598103934665603ull;
    for (auto b : code) {
        h ^= b == 0x65 ? 0x64 : b;
        h *= 1099511628211ull;
    }
    return h;
}
constexpr uintptr_t probe_offset = sizeof(guest_code) + sizeof(guest_return_test);
}

#ifdef DRIVECLUB_AOT_TEST_UNIT
extern "C" void bbr_dispatch(GuestState* s, uint64_t address);
extern "C" void bbr_dirty_entry(GuestState* s, uint64_t address);
extern "C" uint8_t bbr_dirty[];
#endif

namespace {
#ifdef DRIVECLUB_AOT_TEST_UNIT
void add(GuestState* s) {
    if (__atomic_load_n(&bbr_dirty[0], __ATOMIC_ACQUIRE)) {
        bbr_dirty_entry(s, 0);
        return;
    }
    s->gregs[bbaot::RAX] = s->gregs[bbaot::RDI] + s->gregs[bbaot::RSI];
    s->rip = *reinterpret_cast<uint64_t*>(s->gregs[bbaot::RSP]);
    s->gregs[bbaot::RSP] += 8;
}
void check_returns(GuestState* s) {
    const auto host = s->gregs[bbaot::RDI];
    const bool floating = s->gregs[bbaot::RSI] != 0;
    s->gregs[bbaot::RDI] = 21;
    s->gregs[bbaot::RSI] = 34;
    bbr_dispatch(s, host);
    bool matched;
    if (floating) {
        matched = std::bit_cast<double>(s->xmm.sse.data[0][0]) == 22.5 &&
                  std::bit_cast<double>(s->xmm.sse.data[1][0]) == 36.5;
    } else {
        matched = s->gregs[bbaot::RAX] == 22 && s->gregs[bbaot::RDX] == 36;
    }
    s->gregs[bbaot::RAX] = matched;
}
void dispatch_probe(GuestState* s) {
    const auto target = s->gregs[bbaot::RDI];
    const auto calls = s->gregs[bbaot::RSI];
    const auto rsp = s->gregs[bbaot::RSP];
    for (uint64_t i = 0; i < calls; ++i) {
        s->gregs[bbaot::RSI] = i;
        s->gregs[bbaot::RSP] = rsp;
        bbr_dispatch(s, target);
    }
}
struct UnitEntry { uint64_t vaddr; void (*fn)(GuestState*); };
#else
extern "C" void* runtime_low_map(size_t, int);
uint64_t host_add(uint64_t a, uint64_t b) { return a + b + 1; }
uint64_t host_six(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {
    return a + 2*b + 3*c + 4*d + 5*e + 6*f;
}
uint64_t host_many(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f,
                   uint64_t g, uint64_t h, uint64_t i, uint64_t j, uint64_t k, uint64_t l,
                   uint64_t m, uint64_t n, uint64_t o, uint64_t p) {
    return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i + 10*j + 11*k + 12*l +
           13*m + 14*n + 15*o + 16*p;
}
uint64_t host_fp(uint64_t integer, double a, double b, double c, double d, double e,
                 double f, double g, double h) {
    return integer + uint64_t(a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h);
}
struct Words { uint64_t first, second; };
struct Doubles { double first, second; };
struct Large { uint64_t first, second, third; };
Words host_words(uint64_t a, uint64_t b) { return {a + 1, b + 2}; }
Doubles host_doubles(uint64_t a, uint64_t b) { return {a + 1.5, b + 2.5}; }
Large host_large(uint64_t output, uint64_t value) { return {value, value + 1, output ^ value}; }
uint64_t host_reentry(uint64_t entry) {
    const uint64_t args[] = {17, 25};
    return guest_cpu_call(entry, 2, args) + 1;
}
#endif
}
#ifdef DRIVECLUB_AOT_TEST_UNIT
extern "C" {
extern const uint32_t bbr_abi_version = 2;
extern const uint64_t bbr_unit_count = 3;
extern const UnitEntry bbr_units[] = {{0, add}, {sizeof(guest_code), check_returns},
                                     {probe_offset, dispatch_probe}};
extern const uint64_t bbr_unit_hash[] = {hash_code(guest_code), hash_code(guest_return_test),
                                        hash_code(guest_return_test)};
extern const uint8_t bbr_unit_extra[] = {0, 0, 0};
extern const uint64_t bbr_text_end = probe_offset + sizeof(guest_return_test);
uint64_t bbr_image_base = 0;
extern const uint64_t bbr_image_hash = 0;
extern const uint64_t bbr_abi_flags = 2;
uint8_t bbr_dirty[3] = {};
}
#else
int main(int argc, char** argv) {
    if ((argc != 2 && argc != 3) || setenv("BB_AOT", argv[1], 1) != 0) return 1;
    const bool benchmark = argc == 3;
    if (benchmark && setenv("BB_AOT_FIXED_DISPATCH", argv[2], 1) != 0) return 1;
    unsetenv("BB_AOT_ELF");
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    void* image = runtime_low_map(page, PROT_READ | PROT_WRITE);
    if (!image) return 2;
    std::memcpy(image, guest_code, sizeof(guest_code));
    std::memcpy(static_cast<unsigned char*>(image) + sizeof(guest_code),
                guest_return_test, sizeof(guest_return_test));
    std::memcpy(static_cast<unsigned char*>(image) + probe_offset,
                guest_return_test, sizeof(guest_return_test));
    // No executable guest mapping is necessary: only native units can execute.
    guest_cpu_init(runtime_low_map);
    const uintptr_t base = reinterpret_cast<uintptr_t>(image);
    guest_cpu_code(base, page);
    if (benchmark) {
        constexpr uint64_t calls = 8'000'000;
        const uint64_t params[] = {base, calls};
        std::array<double, 5> samples{};
        for (double& sample : samples) {
            const auto start = std::chrono::steady_clock::now();
            if (guest_cpu_call(base + probe_offset, 2, params) != base + calls - 1) return 15;
            sample = std::chrono::duration<double, std::nano>(
                         std::chrono::steady_clock::now() - start).count() / calls;
        }
        std::ranges::sort(samples);
        std::printf("AOT_DISPATCH_BENCH fixed=%s calls=%llu median_ns=%.3f\n",
                    argv[2], static_cast<unsigned long long>(calls * samples.size()), samples[2]);
        return 0;
    }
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
    const uint64_t many[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const auto many_thunk = guest_cpu_host_function(reinterpret_cast<void*>(host_many));
    if (guest_cpu_call(many_thunk, 16, many) != 1496) return 7;
    uint64_t xmm[8];
    for (unsigned i = 0; i < 8; ++i) xmm[i] = std::bit_cast<uint64_t>(double(i + 1));
    const auto fp_thunk = guest_cpu_host_function(reinterpret_cast<void*>(host_fp));
    if (guest_cpu_call_xmm(fp_thunk, 1, args, 8, xmm) != 221) return 8;
    const uint64_t words[] = {guest_cpu_host_function(reinterpret_cast<void*>(host_words)), 0};
    const uint64_t doubles[] = {guest_cpu_host_function(reinterpret_cast<void*>(host_doubles)), 1};
    const uintptr_t return_test_entry = base + sizeof(guest_code);
    if (!guest_cpu_call(return_test_entry, 2, words)) return 9;
    if (!guest_cpu_call(return_test_entry, 2, doubles)) return 10;
    Large large{};
    const uint64_t large_args[] = {reinterpret_cast<uint64_t>(&large), 1234};
    const auto large_thunk = guest_cpu_host_function(reinterpret_cast<void*>(host_large));
    guest_cpu_call(large_thunk, 2, large_args);
    if (large.first != 1234 || large.second != 1235 || large.third != (large_args[0] ^ 1234)) return 11;
    std::puts("PASS: AOT host bridge passes 16 integers, 8 FP arguments, register pairs and indirect returns");
    const auto six = reinterpret_cast<void*>(host_six);
    const auto scalar = guest_cpu_host_function_words(six);
    const auto generic = guest_cpu_host_function(six);
    if (scalar == generic || scalar != guest_cpu_host_function_words(six)) return 12;
    if (guest_cpu_call(scalar, 6, many) != 91 || guest_cpu_call(generic, 6, many) != 91) return 13;
    const auto scalar_nested = guest_cpu_host_function_words(reinterpret_cast<void*>(host_reentry));
    if (guest_cpu_call(scalar_nested, 1, &entry) != 43) return 14;
    std::puts("PASS: AOT scalar bridge, separate generic slots and nested guest reentry");
    guest_cpu_thread_end();
    munmap(image, page);
    std::puts("PASS: AOT dispatch, ARM64 host bridge, nested guest calls and thread isolation");
    return 0;
}
#endif
