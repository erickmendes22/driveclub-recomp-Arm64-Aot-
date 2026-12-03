// Host: c++ -std=c++20 -O2 -Wall -Wextra -Werror -pthread -Igpu/shim
//       tests/test_hle_thread.cpp -o out/test-hle-thread
// Android: use the same command with aarch64-linux-android30-clang++, and run
// with the APK's libc++_shared.so through android/tools/run-bionic-test.py.
// Only guest-runtime hooks are instrumented here. std::thread, stop callbacks,
// TLS, mutexes, condition variables and native joins are the platform's real ones.
#include "core/libraries/kernel/threads.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string_view>
#include <thread>

using Libraries::Kernel::Thread;
using namespace std::chrono_literals;

static void Check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "HLE thread test: line %d: %s\n", line, expression);
        std::abort();
    }
}
#define CHECK(value) Check(bool(value), #value, __LINE__)

class Gate {
public:
    void Open() {
        std::lock_guard lock(mutex);
        open = true;
        changed.notify_all();
    }
    void Wait() {
        std::unique_lock lock(mutex);
        CHECK(changed.wait_for(lock, 5s, [&] { return open; }));
    }
    bool IsOpen() {
        std::lock_guard lock(mutex);
        return open;
    }
private:
    std::mutex mutex;
    std::condition_variable changed;
    bool open = false;
};

struct Hooks {
    Gate* cleanup_entered = nullptr;
    Gate* cleanup_continue = nullptr;
    Gate* fex_entered = nullptr;
    Gate* fex_continue = nullptr;
    const std::atomic<bool>* owner_alive = nullptr;
    const std::atomic<bool>* capture_destroyed = nullptr;
};
static thread_local int native_tls_phase;
static thread_local Hooks* hooks;
static std::atomic<unsigned> attached, cleaned, fex_ended;

extern "C" void runtime_thread_attach_host(const char* name) {
    CHECK(std::string_view(name) == "bb:hle");
    CHECK(native_tls_phase == 0);
    native_tls_phase = 1;
    ++attached;
}

extern "C" void runtime_thread_cleanup() {
    CHECK(native_tls_phase == 1);
    if (hooks) {
        if (hooks->owner_alive) CHECK(hooks->owner_alive->load());
        if (hooks->capture_destroyed) CHECK(hooks->capture_destroyed->load());
        if (hooks->cleanup_entered) hooks->cleanup_entered->Open();
        if (hooks->cleanup_continue) hooks->cleanup_continue->Wait();
    }
    native_tls_phase = 2;
    ++cleaned;
}

extern "C" void guest_cpu_thread_end() {
    CHECK(native_tls_phase == 2);
    if (hooks) {
        if (hooks->owner_alive) CHECK(hooks->owner_alive->load());
        if (hooks->fex_entered) hooks->fex_entered->Open();
        if (hooks->fex_continue) hooks->fex_continue->Wait();
    }
    native_tls_phase = 3;
    ++fex_ended;
    hooks = nullptr;
}

static void CheckCounts(unsigned count) {
    CHECK(attached.load() == count);
    CHECK(cleaned.load() == count);
    CHECK(fex_ended.load() == count);
    CHECK(native_tls_phase == 0); // Worker TLS never became the caller's TLS.
}

static void SelfJoinAndConcurrentOwners() {
    Thread thread;
    CHECK(!thread.Joinable());
    thread.Join();
    thread.Stop();

    Gate entered, allow_self_join, self_joined, leave_function, fex_entered, finish_fex;
    Gate join_started, stop_started, join_returned, stop_returned;
    Hooks plan{.fex_entered = &fex_entered, .fex_continue = &finish_fex};
    thread.Run([&](std::stop_token) {
        hooks = &plan;
        entered.Open();
        allow_self_join.Wait();
        thread.Join(); // Same call made by the AvPlayer decoder at EOF.
        CHECK(thread.Joinable()); // Self-Join must retain the owner's handle.
        self_joined.Open();
        leave_function.Wait();
    });
    entered.Wait();
    std::thread joiner([&] { join_started.Open(); thread.Join(); join_returned.Open(); });
    std::thread stopper([&] { stop_started.Open(); thread.Stop(); stop_returned.Open(); });
    join_started.Wait();
    stop_started.Wait();
    allow_self_join.Open();
    self_joined.Wait();
    CHECK(!join_returned.IsOpen());
    CHECK(!stop_returned.IsOpen());
    leave_function.Open();
    fex_entered.Wait();
    CHECK(!join_returned.IsOpen());
    CHECK(!stop_returned.IsOpen());
    CHECK(thread.Joinable());
    CHECK(cleaned.load() == 1 && fex_ended.load() == 0);
    finish_fex.Open();
    joiner.join();
    stopper.join();
    CHECK(join_returned.IsOpen() && stop_returned.IsOpen());
    CHECK(!thread.Joinable());
    thread.Stop();
    CheckCounts(1);
}

static void ReentrantStopCallback() {
    Thread thread;
    Gate installed, callback_done;
    std::atomic<unsigned> calls{};
    thread.Run([&](std::stop_token token) {
        std::stop_callback callback(token, [&] {
            CHECK(thread.Joinable());
            // request_stop runs this on the external stopper. Waiting here
            // could deadlock with the worker destroying its stop_callback.
            thread.Join();
            thread.Stop();
            ++calls;
            callback_done.Open();
        });
        installed.Open();
        callback_done.Wait();
    });
    installed.Wait();
    thread.Stop();
    CHECK(calls.load() == 1);
    CHECK(!thread.Joinable());
    CheckCounts(2);
}

static void RestartWaitsForCleanup() {
    Thread thread;
    Gate installed, stop_wake, cleanup_entered, finish_cleanup;
    Hooks plan{.cleanup_entered = &cleanup_entered, .cleanup_continue = &finish_cleanup};
    std::atomic<unsigned> replacement_calls{};
    thread.Run([&](std::stop_token token) {
        hooks = &plan;
        std::stop_callback callback(token, [&] { stop_wake.Open(); });
        installed.Open();
        stop_wake.Wait();
    });
    installed.Wait();
    std::thread replacement([&] {
        thread.Run([&](std::stop_token) {
            CHECK(cleaned.load() == 3 && fex_ended.load() == 3);
            ++replacement_calls;
        });
    });
    cleanup_entered.Wait();
    CHECK(replacement_calls.load() == 0);
    finish_cleanup.Open();
    replacement.join();
    thread.Join();
    CHECK(replacement_calls.load() == 1);
    CheckCounts(4);
}

struct Capture {
    explicit Capture(std::atomic<bool>& value) : destroyed(value) {}
    ~Capture() {
        CHECK(native_tls_phase == 1);
        destroyed = true;
    }
    std::atomic<bool>& destroyed;
};

static void CapturesAndOwnerOutliveWorker() {
    std::atomic<bool> alive{true}, capture_destroyed{};
    Gate installed, stop_wake, fex_entered, finish_fex, destructor_returned;
    Hooks plan{.fex_entered = &fex_entered, .fex_continue = &finish_fex,
               .owner_alive = &alive, .capture_destroyed = &capture_destroyed};
    struct Owner {
        struct Lifetime {
            std::atomic<bool>& alive;
            ~Lifetime() { alive = false; }
        } lifetime;
        // Destruction runs worker first, so its destructor must actually stop
        // and join before releasing the fields the callable still references.
        Thread worker;
        explicit Owner(std::atomic<bool>& alive) : lifetime{alive} {}
    };
    auto owner = std::make_unique<Owner>(alive);
    auto* owner_ptr = owner.get();
    auto capture = std::make_shared<Capture>(capture_destroyed);
    owner->worker.Run([&, capture, owner_ptr](std::stop_token token) {
        hooks = &plan;
        std::stop_callback callback(token, [&] { stop_wake.Open(); });
        installed.Open();
        stop_wake.Wait();
        CHECK(owner_ptr->lifetime.alive.load());
    });
    capture.reset();
    installed.Wait();
    std::thread destroyer([&] { owner.reset(); destructor_returned.Open(); });
    fex_entered.Wait();
    CHECK(alive.load() && capture_destroyed.load());
    CHECK(!destructor_returned.IsOpen());
    finish_fex.Open();
    destroyer.join();
    CHECK(!alive.load() && destructor_returned.IsOpen());
    CheckCounts(5);
}

static void DecoderDemuxerStopRace() {
    // Replay the real ownership graph: the demuxer joins both decoders, each
    // worker self-Joins, and the player owner concurrently Stops all three.
    constexpr unsigned rounds = 32;
    for (unsigned round = 0; round < rounds; ++round) {
        Thread video, audio, demuxer;
        Gate video_ready, audio_ready, demuxer_ready, leave_video, leave_audio;
        std::atomic<unsigned> returned{};
        video.Run([&](std::stop_token token) {
            std::stop_callback wake(token, [&] { leave_video.Open(); });
            video_ready.Open();
            leave_video.Wait();
            video.Join();
            ++returned;
        });
        audio.Run([&](std::stop_token token) {
            std::stop_callback wake(token, [&] { leave_audio.Open(); });
            audio_ready.Open();
            leave_audio.Wait();
            audio.Join();
            ++returned;
        });
        demuxer.Run([&](std::stop_token) {
            demuxer_ready.Open();
            video.Join();
            audio.Join();
            demuxer.Join();
            ++returned;
        });
        video_ready.Wait();
        audio_ready.Wait();
        demuxer_ready.Wait();
        std::thread other_owner([&] { video.Join(); audio.Join(); demuxer.Join(); });
        video.Stop();
        audio.Stop();
        demuxer.Stop();
        other_owner.join();
        CHECK(returned.load() == 3);
        CHECK(!video.Joinable() && !audio.Joinable() && !demuxer.Joinable());
        CheckCounts(5 + (round + 1) * 3);
    }
}

int main() {
    SelfJoinAndConcurrentOwners();
    std::puts("PASS: self-Join, concurrent Join/Stop and TLS/FEX completion");
    ReentrantStopCallback();
    std::puts("PASS: synchronous stop callback re-entry");
    RestartWaitsForCleanup();
    std::puts("PASS: restart waits for previous cleanup");
    CapturesAndOwnerOutliveWorker();
    std::puts("PASS: callable destruction, TLS, FEX, then owner destruction");
    DecoderDemuxerStopRace();
    std::puts("PASS: 32 decoder/demuxer EOF and player-stop races");
    std::printf("HLE thread lifecycle: %u native threads, all joined and cleaned exactly once\n",
                attached.load());
}
