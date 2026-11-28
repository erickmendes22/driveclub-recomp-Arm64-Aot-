// bbport: host threads that may call guest code (AvPlayer allocator callbacks).
// Each thread gets a guest TCB (GS base, TLS) from the C runtime before running.
#pragma once
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include "../../../../../src/guest_cpu.h"

extern "C" void runtime_thread_attach_host(const char* name);
extern "C" void runtime_thread_cleanup(void);

namespace Libraries::Kernel {
class Thread {
public:
    Thread() = default;
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;

    ~Thread() {
        const auto run = Snapshot();
        // AvPlayer's functions capture their owner by this. Destroying that
        // owner from its worker cannot be made safe by detaching the pthread.
        if (IsWorker(run) || IsStopCallback(run.get())) {
            std::fprintf(stderr, "HLE thread: destruction from its own worker/stop callback\n");
            std::terminate();
        }
        StopRun(run);
    }

    void Run(std::function<void(std::stop_token)>&& func) {
        const auto previous = Snapshot();
        if (IsWorker(previous) || IsStopCallback(previous.get())) {
            throw std::logic_error("HLE thread: cannot restart from its own worker/stop callback");
        }
        // A replacement must finish the previous callable and its guest TLS
        // before publishing another run. Join/Stop never hold this mutex.
        std::lock_guard start_lock(start_mutex);
        StopRun(Snapshot());

        auto run = std::make_shared<RunState>();
        // Publish the handle before the callable can re-enter this object.
        std::lock_guard state_lock(state_mutex);
        run->thread = std::thread([run, func = std::move(func)]() mutable {
            WorkerScope worker(run.get());
            runtime_thread_attach_host("bb:hle");
            Finish finish{*run, func};
            func(run->stop.get_token());
        });
        state = std::move(run);
    }

    // AvPlayer calls Join at the end of its own decoder/demuxer functions.
    // That is only a completion notification: the owner still has to join the
    // native handle. Concurrent external joins share that one operation.
    // In particular, Bionic rejects detach once another pthread_join has
    // claimed the target: platform_bionic/libc/bionic/pthread_detach.cpp.
    void Join() { JoinRun(Snapshot()); }

    bool Joinable() const {
        const auto run = Snapshot();
        if (!run) return false;
        std::lock_guard lock(run->mutex);
        // Completed workers remain joinable until an external owner reaps them.
        // AvPlayerSource::Stop therefore still drains all handles after EOF.
        return !run->joined;
    }

    void Stop() { StopRun(Snapshot()); }

private:
    struct RunState {
        std::mutex mutex;
        std::condition_variable changed;
        std::thread thread;
        std::stop_source stop;
        bool finished = false;
        bool joining = false;
        bool joined = false;
    };

    struct WorkerScope {
        RunState* previous;
        explicit WorkerScope(RunState* run) : previous(current_run) { current_run = run; }
        ~WorkerScope() { current_run = previous; }
    };
    static inline thread_local RunState* current_run = nullptr;

    struct Finish {
        RunState& run;
        std::function<void(std::stop_token)>& func;

        ~Finish() {
            // Captured resources and TLS destructors may call the guest. The
            // FEX context must outlive both, including on a C++ unwind.
            func = {};
            runtime_thread_cleanup();
            guest_cpu_thread_end();
            {
                std::lock_guard lock(run.mutex);
                run.finished = true;
            }
            run.changed.notify_all();
        }
    };

    // request_stop executes callbacks synchronously on its caller. A callback
    // may re-enter Join/Stop; let the outer Stop perform the wait, rather than
    // waiting for a worker which is itself destroying that callback.
    struct StopRequest {
        const RunState* run;
        StopRequest* previous;
        explicit StopRequest(const RunState* value) : run(value), previous(stop_request) {
            stop_request = this;
        }
        ~StopRequest() { stop_request = previous; }
    };
    static inline thread_local StopRequest* stop_request = nullptr;

    static bool IsStopCallback(const RunState* run) {
        if (!run) return false;
        for (auto* request = stop_request; request; request = request->previous) {
            if (request->run == run) return true;
        }
        return false;
    }

    static bool IsWorker(const std::shared_ptr<RunState>& run) {
        return run && current_run == run.get();
    }

    std::shared_ptr<RunState> Snapshot() const {
        std::lock_guard lock(state_mutex);
        return state;
    }

    static void JoinRun(const std::shared_ptr<RunState>& run) {
        if (!run || IsWorker(run) || IsStopCallback(run.get())) return;
        std::unique_lock lock(run->mutex);
        run->changed.wait(lock, [&] {
            return run->joined || (run->finished && !run->joining);
        });
        if (run->joined) return;
        run->joining = true;
        lock.unlock();

        try {
            // No other code touches this std::thread while joining is true.
            // Wait for native thread exit too, not just our completion flag.
            run->thread.join();
        } catch (const std::system_error& error) {
            // This is an ownership/platform invariant failure. Do not pretend
            // the join succeeded or free an owner still used by native code.
            std::fprintf(stderr, "HLE thread: native join failed after cleanup: %s\n", error.what());
            std::terminate();
        }

        lock.lock();
        run->joined = true;
        run->joining = false;
        lock.unlock();
        run->changed.notify_all();
    }

    static void StopRun(const std::shared_ptr<RunState>& run) {
        if (!run) return;
        if (!IsStopCallback(run.get())) {
            StopRequest request(run.get());
            run->stop.request_stop();
        }
        JoinRun(run);
    }

    std::mutex start_mutex;
    mutable std::mutex state_mutex;
    std::shared_ptr<RunState> state;
};
} // namespace Libraries::Kernel
