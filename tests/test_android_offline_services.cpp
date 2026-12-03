// Exercise production providers from the library extracted from the APK on
// ARM64 Bionic. No game files, Vulkan device, online session or Android UI are
// needed. Host tests cover concurrency/OOM; this gate checks the shipped ABI,
// provider routing, output footprints and unavailable-service results.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include "fixtures/runtime_provider_cases.h"

#if !defined(__ANDROID__) || !defined(__aarch64__)
#error "Build for Android ARM64 and execute with the Bionic runtime"
#endif

namespace {
using Resolve = std::uintptr_t (*)(const char*, int);
using Result = std::int32_t;

void Require(bool condition, const char* description) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: actual APK offline service: %s\n", description);
        std::exit(1);
    }
}
template <typename Function>
Function Import(Resolve resolve, const char* symbol) {
    for (const auto& item : runtime_provider_cases) {
        if (item.is_data || !item.symbol || std::strcmp(item.symbol, symbol)) continue;
        const auto address = resolve(item.name, 0);
        Require(address != 0, symbol);
        return reinterpret_cast<Function>(address);
    }
    Require(false, symbol);
    return nullptr;
}
template <std::size_t Size>
bool Filled(const std::array<unsigned char, Size>& value, unsigned char byte,
            std::size_t begin = 0, std::size_t end = Size) {
    for (std::size_t i = begin; i < end; ++i) if (value[i] != byte) return false;
    return true;
}
void Streaming(Resolve resolve) {
    const auto init = Import<Result (*)(std::uint64_t)>(resolve, "sceGameLiveStreamingInitialize");
    const auto term = Import<Result (*)()>(resolve, "sceGameLiveStreamingTerminate");
    const auto status = Import<Result (*)(void*)>(resolve, "sceGameLiveStreamingGetCurrentStatus");
    const auto program = Import<Result (*)(void*)>(resolve, "sceGameLiveStreamingGetProgramInfo");
    const auto post = Import<Result (*)(const char*)>(resolve, "sceGameLiveStreamingPostSocialMessage");
    std::array<unsigned char, 104> output; output.fill(0xa5);
    Require(status(output.data() + 16) == static_cast<Result>(0x80a00004), "streaming before init");
    Require(Filled(output, 0xa5), "failed streaming query preserves output");
    Require(init(UINT64_C(0x100004000)) == static_cast<Result>(0x80a00008), "64-bit heap argument is not truncated");
    Require(init(0x4000) == 0, "streaming local initialization");
    Require(init(0x4000) == static_cast<Result>(0x80a00003), "streaming duplicate init");
    Require(status(output.data() + 16) == 0, "streaming status v1");
    Require(Filled(output, 0xa5, 0, 16) && Filled(output, 0xa5, 88, 104), "72-byte status footprint");
    Require(Filled(output, 0, 16, 24) && Filled(output, 0xff, 24, 28) && Filled(output, 0, 28, 88),
            "inactive status: no broadcast, spectators or broadcasting user");
    for (const char* name : {"sceGameLiveStreamingEnableLiveStreaming",
                             "sceGameLiveStreamingPermitLiveStreaming",
                             "sceGameLiveStreamingPermitServerSideRecording"}) {
        const auto toggle = Import<Result (*)(bool)>(resolve, name);
        Require(toggle(true) == static_cast<Result>(0x80a00008) &&
                toggle(false) == static_cast<Result>(0x80a00008), "broadcast policy remains unsupported");
    }
    output.fill(0xa5);
    Require(program(output.data()) == static_cast<Result>(0x80a00007), "absent broadcast program");
    Require(Filled(output, 0xa5), "absent program does not alter opaque output");
    Require(post("offline test") == static_cast<Result>(0x80a00008), "social publication unavailable");
    Require(term() == 0 && term() == static_cast<Result>(0x80a00004), "streaming termination");
}
void SharePlay(Resolve resolve) {
    const auto init = Import<Result (*)(void*, std::size_t)>(resolve, "sceSharePlayInitialize");
    const auto term = Import<Result (*)()>(resolve, "sceSharePlayTerminate");
    const auto info = Import<Result (*)(void*)>(resolve, "sceSharePlayGetCurrentConnectionInfo");
    alignas(64) std::array<unsigned char, 0x1800> heap{};
    std::array<unsigned char, 88> output; output.fill(0x5a);
    Require(info(output.data() + 16) == static_cast<Result>(0x810e0004), "SharePlay before init");
    Require(Filled(output, 0x5a), "failed SharePlay query preserves output");
    Require(init(heap.data(), heap.size()) == 0, "SharePlay caller-owned heap");
    Require(info(output.data() + 16) == 0, "SharePlay dormant query");
    Require(Filled(output, 0x5a, 0, 16) && Filled(output, 0, 16, 72) && Filled(output, 0x5a, 72, 88),
            "56-byte dormant SharePlay result without invented peer identities");
    Require(term() == 0 && term() == static_cast<Result>(0x810e0004), "SharePlay termination");
    Require(Filled(heap, 0), "SharePlay leaves the caller-owned work area intact");
}
void UnavailableServices(Resolve resolve) {
    const auto companion_init = Import<Result (*)(const void*)>(resolve, "sceCompanionHttpdInitialize2");
    const auto companion_event = Import<Result (*)(void*)>(resolve, "sceCompanionHttpdGetEvent");
    std::array<unsigned char, 104> option{};
    std::array<unsigned char, 128> output; output.fill(0xa5);
    Require(companion_init(option.data()) == static_cast<Result>(0x80e4000d), "Companion backend disconnected");
    Require(companion_event(output.data()) == static_cast<Result>(0x80e40006), "Companion has no event queue");
    Require(Filled(output, 0xa5), "Companion does not fabricate events");
    for (const char* name : {"sceCompanionHttpdStart", "sceCompanionHttpdStop",
                             "sceCompanionHttpdUnregisterRequestCallback", "sceCompanionHttpdTerminate"})
        Require(Import<Result (*)()>(resolve, name)() == static_cast<Result>(0x80e40006), name);

    const auto message_init = Import<Result (*)(std::uint64_t, void*)>(resolve, "sceNpInGameMessageInitialize");
    const auto create = Import<Result (*)(Result)>(resolve, "sceNpInGameMessageCreateHandle");
    const auto remove = Import<Result (*)(Result, Result)>(resolve, "sceNpInGameMessageDeleteHandle");
    const auto prepare = Import<Result (*)(Result, Result, const void*, std::uintptr_t, void*)>(resolve, "sceNpInGameMessagePrepare");
    const auto send = Import<Result (*)(Result, const void*, const void*, const void*)>(resolve, "sceNpInGameMessageSendData");
    Require(message_init(0x4000, nullptr) == static_cast<Result>(0x80552b04), "messages are signed out");
    Require(create(-1) == static_cast<Result>(0x80552b03) && remove(-1, 1) == static_cast<Result>(0x80552b03),
            "no fabricated messaging context or handle");
    Require(prepare(-1, 1, nullptr, 0, output.data()) == static_cast<Result>(0x80552b03), "no messaging callback registration");
    Require(send(-1, output.data(), output.data(), output.data()) == static_cast<Result>(0x80552b03), "no message send");
    Require(Filled(output, 0xa5), "offline message paths preserve payloads");
    Require(Import<Result (*)(Result)>(resolve, "sceNpLookupCreateRequest")(1) == static_cast<Result>(0x80550705),
            "lookup has no PSN login");
    const auto identity = Import<Result (*)(void*)>(resolve, "sceKernelGetOpenPsId");
    Require(identity(output.data()) == static_cast<Result>(0x8002004e), "console identity unavailable");
    Require(Filled(output, 0xa5), "no fabricated console identity");
}
void FacebookDialog(Resolve resolve) {
    const auto status = Import<Result (*)()>(resolve, "sceNpSnsFacebookDialogUpdateStatus");
    const auto init = Import<Result (*)()>(resolve, "sceNpSnsFacebookDialogInitialize");
    const auto open = Import<Result (*)(const void*)>(resolve, "sceNpSnsFacebookDialogOpen");
    const auto result = Import<Result (*)(void*)>(resolve, "sceNpSnsFacebookDialogGetResult");
    std::array<unsigned char, 256> payload; payload.fill(0xa5);
    Require(status() == 0 && status() == 0, "Facebook polling is valid without an open dialog");
    Require(init() == static_cast<Result>(0x80b8000f), "Facebook dialog backend unsupported");
    Require(open(payload.data()) == static_cast<Result>(0x80b80003), "Facebook open fails explicitly");
    Require(result(payload.data()) == static_cast<Result>(0x80b80003), "no fabricated Facebook result");
    Require(Filled(payload, 0xa5), "Facebook does not interpret or modify opaque payloads");
    for (const char* name : {"sceNpSnsFacebookDialogClose", "sceNpSnsFacebookDialogTerminate"})
        Require(Import<Result (*)()>(resolve, name)() == static_cast<Result>(0x80b80003), name);
    Require(status() == 0, "failed Facebook open never creates a running/finished dialog");
}
} // namespace

int main() {
    void* library = dlopen("libdriveclub_game.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) std::fprintf(stderr, "dlopen: %s\n", dlerror());
    Require(library != nullptr, "load real APK library with Bionic dependencies");
    const auto start = reinterpret_cast<void (*)(std::uint64_t)>(dlsym(library, "runtime_start"));
    const auto resolve = reinterpret_cast<Resolve>(dlsym(library, "runtime_resolve"));
    Require(start && resolve, "exported production runtime entry points");
    start(1);
    Streaming(resolve);
    SharePlay(resolve);
    UnavailableServices(resolve);
    FacebookDialog(resolve);
    std::puts("PASS: actual ARM64 Bionic APK library implements offline streaming/sharing states, "
              "exact output sizes, absent Facebook dialog polling and explicit unavailable Companion/NP/identity contracts.");
    return 0;
}
