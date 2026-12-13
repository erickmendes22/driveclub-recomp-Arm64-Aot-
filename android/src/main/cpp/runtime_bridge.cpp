#include "bbport_android_adpf.h"

#ifdef BB_ANDROID_PGO_CAPTURE
extern "C" void bbgpu_write_pgo();
#endif

#include "runtime_android.h"
#include "gpu/bbgpu.h"
#include <android/native_window_jni.h>
#include <jni.h>
#include "vulkan_driver.h"
#include "performance_options.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

extern "C" int driveclub_runtime_main(int argc, char **argv);
extern "C" void runtime_capture_set_screenshot_hook(int (*hook)(int enabled));
extern "C" int bbgpu_android_graphics_capture(const char* archive);
extern "C" void bbgpu_android_graphics_trial(int mode);
extern "C" void bbgpu_android_fill_screen(bool enabled);

extern "C" JNIEXPORT void JNICALL Java_org_driveclub_port_GameActivity_fillScreenNative(
        JNIEnv*, jclass, jboolean enabled) {
    bbgpu_android_fill_screen(enabled == JNI_TRUE);
}


namespace {
JavaVM *vm;
jobject files;
jmethodID open_file, stat_file, list_files, resolve_file;
jclass missing_file, denied_file;
std::atomic<bool> started{false};
thread_local unsigned java_callback_depth;
std::mutex screenshot_mutex;
jobject screenshot_activity;
jmethodID apply_screenshot_policy;

int configure_performance(const std::string& prepared, jint fsr_mode) {
    static constexpr jint fsr_native_aa = 5;
    static constexpr const char* scales[] = {"native", "native", "quality", "balanced", "performance"};
    if (fsr_mode < 0 || fsr_mode > 14) return EINVAL;
    // Map retired GSR mode IDs before configuring the native renderer.
    if (fsr_mode > 0 && fsr_mode < fsr_native_aa) fsr_mode += fsr_native_aa - 1;
    const std::string path = prepared + "/work/prep/android-options.txt";
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) return errno;
    char data[257];
    const size_t size = std::fread(data, 1, sizeof(data), file);
    const bool failed = std::ferror(file);
    std::fclose(file);
    AndroidPerformance::Options options;
    if (failed) return EIO;
    if (!AndroidPerformance::Parse(std::string_view(data, size), options)) return EINVAL;
    if (fsr_mode != 0 && options.disable_motion_blur) {
        std::puts("GPU_TEMPORAL disabled: prepared profile removes motion blur and depth of field");
        fsr_mode = 0;
    }
    const bool lite = fsr_mode >= 9 && options.output_height == 720;
    if (setenv("DC_LITE", lite ? (fsr_mode % 2 == 0 ? "npu" : "gpu") : "off", 1)) return errno;
    if (fsr_mode >= 9) fsr_mode = 6 + (fsr_mode - 9) / 2; // Match the selected scale even on fallback.
    const char* temporal = fsr_mode == 0 ? "off" : "fsr3";
    const int scale = fsr_mode == 0 ? 0 : fsr_mode - fsr_native_aa + 1;
    if (setenv("BB_AA", temporal, 1) ||
        setenv("BB_AA_SCALE", scales[scale], 1) ||
        setenv("BB_UPSCALER", "none", 1) || setenv("BB_FRAME_GEN", "off", 1)) return errno;
    std::printf("GPU_TEMPORAL backend=%s mode=%s\n", lite ? "lite720" : temporal, fsr_mode ? scales[scale] : "off");
#ifdef DRIVECLUB_ANDROID_AOT
    const auto effects = std::to_string(options.graphics_patches);
    const int flags = (options.disable_motion_blur ? 1 : 0) |
                      (options.disable_photomode_processing ? 2 : 0) |
                      (options.free_photomode_camera ? 4 : 0);
    const auto profile = std::to_string(options.internal_height) + ":" + std::to_string(options.output_height)
                         + ":" + std::to_string(options.frame_mode) + ":" + std::to_string(flags);
    if (setenv("BB_AOT_EFFECTS", effects.c_str(), 1) ||
        setenv("BB_AOT_PROFILE", profile.c_str(), 1)) return errno;
#endif
    const auto cap = std::to_string(options.FrameLimit());
    // Explicitly set the limit and matching game timing patch. Merely ignoring
    // the guest flip rate changes simulation speed. Intro pacing remains active
    // while a video is playing and restores this limit after the player stops.
    if (setenv("BB_FPS_CAP", cap.c_str(), 1) || setenv("BB_FPS_LIMIT", cap.c_str(), 1) ||
        setenv("BB_VBLANK_HZ", "60", 1) ||
        setenv("BB_PRESENT_MODE", options.PresentMode(), 1)) return errno;
    // These variables opt into the renderer's compatibility path for guest
    // startup resolution patches. Native 1080p keeps the normal path; selecting
    // a smaller size does not implicitly enable temporal upscaling or AA.
    if (options.FixedResolution()) {
        if (setenv("BB_RENDER_RES", options.RenderResolution().c_str(), 1) ||
            setenv("BB_OUTPUT_RES", options.OutputResolution().c_str(), 1)) return errno;
    } else if (unsetenv("BB_RENDER_RES") || unsetenv("BB_OUTPUT_RES")) return errno;
    std::printf("Android: applied performance profile: %s; cap=%d FPS; render=%s; output=%s; "
                "motion blur/DOF=%s; photomode processing=%s; photomode camera=%s; requested present=%s\n",
                options.frame_mode == 0 ? "original 30" : options.frame_mode == 1 ? "fixed 60" :
                options.frame_mode == 3 ? "capped deltatime" : "unlocked deltatime (experimental)",
                options.FrameLimit(), scale > 1 ? "temporal preset" : options.RenderResolution().c_str(),
                options.OutputResolution().c_str(),
                options.disable_motion_blur ? "off" : "original", options.disable_photomode_processing ? "off" : "original",
                options.free_photomode_camera ? "unrestricted" : "original", options.PresentMode());
    std::printf("Android: executable patches SSR=%s heat_haze=%s extra_FXAA=%s lens_dust=%s AO_volumes=%s\n",
                options.graphics_patches & 1 ? "off" : "original",
                options.graphics_patches & 2 ? "off" : "original",
                options.graphics_patches & 4 ? "off" : "original",
                options.graphics_patches & 8 ? "off" : "original",
                options.graphics_patches & 16 ? "off" : "original");
    if (options.frame_mode == 2 || (options.frame_mode == 3 && options.variable_fps_limit >= 90))
        std::puts("Android: experimental high-FPS timing; camera and replay behavior requires device validation");
    return 0;
}

double game_cpu_percent() {
    using Clock = std::chrono::steady_clock;
    static const long cores = sysconf(_SC_NPROCESSORS_ONLN);
    static thread_local Clock::time_point previous_wall{};
    static thread_local double previous_cpu = -1;
    timespec time{};
    if (cores <= 0 || clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &time) != 0) return -1;
    const auto now = Clock::now();
    const double cpu = double(time.tv_sec) + double(time.tv_nsec) * 1e-9;
    const double elapsed = std::chrono::duration<double>(now - previous_wall).count();
    const double load = previous_cpu >= 0 && elapsed > 0 && elapsed <= 2.0
                            ? std::clamp(100.0 * (cpu - previous_cpu) / (elapsed * cores), 0.0, 100.0)
                            : -1.0;
    previous_wall = now;
    previous_cpu = cpu;
    return load;
}

double kgsl_gpu_percent() {
    // A denied sysfs node is common for unprivileged apps. Probe it only once.
    static thread_local bool readable = true;
    if (!readable) return -1;
    FILE* file = std::fopen("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", "r");
    if (!file) {
        readable = false;
        return -1;
    }
    unsigned percent{};
    const bool valid = std::fscanf(file, "%u", &percent) == 1 && percent <= 100;
    std::fclose(file);
    return valid ? double(percent) : -1;
}

double resident_bytes() {
    // Current resident process pages, not the guest's reserved virtual address
    // space or a peak from getrusage. Shared mappings count in this RSS metric.
    FILE* file = std::fopen("/proc/self/statm", "r");
    if (!file) return -1;
    unsigned long long virtual_pages = 0, resident_pages = 0;
    const bool valid = std::fscanf(file, "%llu %llu", &virtual_pages, &resident_pages) == 2;
    std::fclose(file);
    const long page_size = sysconf(_SC_PAGESIZE);
    return valid && page_size > 0 ? double(resident_pages) * double(page_size) : -1;
}

class Env {
    JNIEnv *env_ = nullptr;
    bool attached_ = false;
public:
    Env() {
        ++java_callback_depth;
        if (!vm) return;
        if (vm->GetEnv(reinterpret_cast<void **>(&env_), JNI_VERSION_1_6) == JNI_EDETACHED) {
            if (vm->AttachCurrentThread(&env_, nullptr) == JNI_OK) attached_ = true;
            else env_ = nullptr;
        }
    }
    ~Env() { if (attached_) vm->DetachCurrentThread(); --java_callback_depth; }
    JNIEnv *get() const { return env_; }
};

int screenshot_policy(int enabled) {
    Env attached;
    JNIEnv *env = attached.get();
    if (!env) return -1;
    jobject activity = nullptr;
    jmethodID apply = nullptr;
    {
        std::lock_guard lock(screenshot_mutex);
        if (screenshot_activity) {
            activity = env->NewLocalRef(screenshot_activity);
            apply = apply_screenshot_policy;
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        if (activity) env->DeleteLocalRef(activity);
        return -1;
    }
    if (!activity || !apply) {
        if (activity) env->DeleteLocalRef(activity);
        return -1;
    }
    // No native mutex crosses the call: Java waits for the UI to acknowledge the
    // window policy. The local reference survives concurrent hook retirement.
    const jboolean applied = env->CallBooleanMethod(activity, apply, enabled ? JNI_TRUE : JNI_FALSE);
    const bool failed = env->ExceptionCheck();
    if (failed) env->ExceptionClear();
    env->DeleteLocalRef(activity);
    if (failed || applied != JNI_TRUE) {
        std::fprintf(stderr, "Android: screenshot window policy was not applied (%s)\n",
                     enabled ? "enable" : "disable");
        return -1;
    }
    return 0;
}

class ScreenshotBinding {
    JNIEnv *env_;
    bool installed_ = false;
public:
    explicit ScreenshotBinding(JNIEnv *env) : env_(env) {}
    int initialize(jobject activity) {
        if (!activity) return EINVAL;
        jclass cls = env_->GetObjectClass(activity);
        jmethodID apply = cls ? env_->GetMethodID(cls, "applyScreenshotPolicy", "(Z)Z") : nullptr;
        if (cls) env_->DeleteLocalRef(cls);
        if (env_->ExceptionCheck() || !apply) {
            env_->ExceptionClear();
            return EINVAL;
        }
        jobject reference = env_->NewGlobalRef(activity);
        if (env_->ExceptionCheck() || !reference) {
            env_->ExceptionClear();
            if (reference) env_->DeleteGlobalRef(reference);
            return ENOMEM;
        }
        {
            std::lock_guard lock(screenshot_mutex);
            screenshot_activity = reference;
            apply_screenshot_policy = apply;
        }
        runtime_capture_set_screenshot_hook(screenshot_policy);
        installed_ = true;
        return 0;
    }
    ~ScreenshotBinding() {
        if (!installed_) return;
        runtime_capture_set_screenshot_hook(nullptr);
        jobject reference;
        {
            std::lock_guard lock(screenshot_mutex);
            reference = screenshot_activity;
            screenshot_activity = nullptr;
            apply_screenshot_policy = nullptr;
        }
        if (reference) env_->DeleteGlobalRef(reference);
    }
};

int exception_errno(JNIEnv *env) {
    if (!env->ExceptionCheck()) return 0;
    jthrowable exception = env->ExceptionOccurred();
    env->ExceptionClear();
    int error = EIO;
    if (env->IsInstanceOf(exception, missing_file)) error = ENOENT;
    else if (env->IsInstanceOf(exception, denied_file)) error = EACCES;
    if (error != ENOENT) {
        std::fprintf(stderr, "Android: document provider failed (%s)\n", std::strerror(error));
        jclass cls = env->GetObjectClass(exception);
        jmethodID describe = cls ? env->GetMethodID(cls, "toString", "()Ljava/lang/String;") : nullptr;
        auto message = describe ? static_cast<jstring>(env->CallObjectMethod(exception, describe)) : nullptr;
        if (!env->ExceptionCheck() && message) {
            const char *text = env->GetStringUTFChars(message, nullptr);
            if (text) {
                std::fprintf(stderr, "Android: %.1024s\n", text);
                env->ReleaseStringUTFChars(message, text);
            }
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        if (message) env->DeleteLocalRef(message);
        if (cls) env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(exception);
    return error;
}

/* The native callbacks accept guest paths. Providers receive only validated
 * relative paths beneath the two explicitly selected trees. */
int relative_path(const char *path, std::string &relative) {
    if (!path || !*path) return ENOENT;
    if (!std::strncmp(path, "/app0", 5) && (!path[5] || path[5] == '/')) path += 5;
    else if (!std::strncmp(path, "/hostapp", 8) && (!path[8] || path[8] == '/')) path += 8;
    else if (*path == '/') return EACCES;
    while (*path == '/') ++path;
    relative.clear();
    while (*path) {
        const char *end = std::strchr(path, '/');
        if (!end) end = path + std::strlen(path);
        std::string part(path, end);
        if (part == "..") return EACCES;
        if (!part.empty() && part != ".") {
            if (!relative.empty()) relative += '/';
            relative += part;
        }
        path = *end ? end + 1 : end;
    }
    return relative.size() < 1024 ? 0 : ENAMETOOLONG;
}

std::string utf(JNIEnv *env, jstring text) {
    if (!text) return {};
    const char *bytes = env->GetStringUTFChars(text, nullptr);
    if (!bytes) return {};
    std::string result(bytes);
    env->ReleaseStringUTFChars(text, bytes);
    return result;
}

int initialize_files(JNIEnv *env, jobject provider) {
    if (!provider || env->GetJavaVM(&vm) != JNI_OK) return EINVAL;
    jclass cls = env->GetObjectClass(provider);
    open_file = env->GetMethodID(cls, "openFile", "(Ljava/lang/String;)I");
    stat_file = env->GetMethodID(cls, "statFile", "(Ljava/lang/String;)[J");
    list_files = env->GetMethodID(cls, "listFiles", "(Ljava/lang/String;)[Ljava/lang/String;");
    resolve_file = env->GetMethodID(cls, "resolveFile", "(Ljava/lang/String;)Ljava/lang/String;");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() || !open_file || !stat_file || !list_files || !resolve_file) return EINVAL;
    jclass missing = env->FindClass("java/io/FileNotFoundException");
    jclass denied = env->FindClass("java/lang/SecurityException");
    if (!missing || !denied) return EINVAL;
    missing_file = static_cast<jclass>(env->NewGlobalRef(missing));
    denied_file = static_cast<jclass>(env->NewGlobalRef(denied));
    files = env->NewGlobalRef(provider);
    env->DeleteLocalRef(missing);
    env->DeleteLocalRef(denied);
    return files && missing_file && denied_file ? 0 : ENOMEM;
}
}

extern "C" int driveclub_android_files_active(void) { return files != nullptr; }
extern "C" int driveclub_android_in_java(void) { return java_callback_depth != 0; }
extern "C" int driveclub_android_is_game_path(const char *path) {
    if (!files || !path || !*path) return 0;
    return *path != '/' || (!std::strncmp(path, "/app0", 5) && (!path[5] || path[5] == '/')) ||
           (!std::strncmp(path, "/hostapp", 8) && (!path[8] || path[8] == '/'));
}
extern "C" int driveclub_android_open(const char *path) {
    std::string relative;
    if (int error = relative_path(path, relative)) return -error;
    Env attached;
    JNIEnv *env = attached.get();
    if (!env || !files) return -EIO;
    jstring name = env->NewStringUTF(relative.c_str());
    if (!name) return -ENOMEM;
    const int fd = env->CallIntMethod(files, open_file, name);
    env->DeleteLocalRef(name);
    if (int error = exception_errno(env)) return -error;
    if (fd < 0) return fd; // Java may return a negative host errno directly.
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (lseek(fd, 0, SEEK_CUR) < 0) {
        const int error = errno;
        std::fprintf(stderr, "Android: %s is not seekable; select a local game folder\n", relative.c_str());
        close(fd);
        return -error;
    }
    return fd;
}
extern "C" int driveclub_android_stat(const char *path, struct stat *out) {
    if (!out) return EFAULT;
    std::string relative;
    if (int error = relative_path(path, relative)) return error;
    Env attached;
    JNIEnv *env = attached.get();
    if (!env || !files) return EIO;
    jstring name = env->NewStringUTF(relative.c_str());
    if (!name) return ENOMEM;
    auto data = static_cast<jlongArray>(env->CallObjectMethod(files, stat_file, name));
    env->DeleteLocalRef(name);
    if (int error = exception_errno(env)) return error;
    if (!data) return ENOENT;
    if (env->GetArrayLength(data) != 3) { env->DeleteLocalRef(data); return EIO; }
    jlong values[3];
    env->GetLongArrayRegion(data, 0, 3, values);
    env->DeleteLocalRef(data);
    if (int error = exception_errno(env)) return error;
    std::memset(out, 0, sizeof(*out));
    out->st_mode = (values[2] ? S_IFDIR | 0555 : S_IFREG | 0444);
    out->st_nlink = 1;
    out->st_size = values[0] > 0 ? values[0] : 0;
    out->st_blksize = 4096;
    out->st_blocks = (out->st_size + 511) / 512;
    out->st_mtim.tv_sec = values[1] / 1000;
    out->st_mtim.tv_nsec = (values[1] % 1000) * 1000000;
    out->st_atim = out->st_ctim = out->st_mtim;
    return 0;
}
extern "C" int driveclub_android_list(const char *path, char ***entries, size_t *count) {
    *entries = nullptr; *count = 0;
    std::string relative;
    if (int error = relative_path(path, relative)) return error;
    Env attached;
    JNIEnv *env = attached.get();
    if (!env || !files) return EIO;
    jstring name = env->NewStringUTF(relative.c_str());
    if (!name) return ENOMEM;
    auto data = static_cast<jobjectArray>(env->CallObjectMethod(files, list_files, name));
    env->DeleteLocalRef(name);
    if (int error = exception_errno(env)) return error;
    if (!data) return ENOENT;
    const size_t n = static_cast<size_t>(env->GetArrayLength(data));
    char **result = static_cast<char **>(std::calloc(n ? n : 1, sizeof(char *)));
    if (!result) { env->DeleteLocalRef(data); return ENOMEM; }
    int error = 0;
    for (size_t i = 0; i < n; ++i) {
        auto value = static_cast<jstring>(env->GetObjectArrayElement(data, static_cast<jsize>(i)));
        const std::string text = utf(env, value);
        if (value) env->DeleteLocalRef(value);
        if (env->ExceptionCheck()) { error = exception_errno(env); break; }
        if (text.size() < 3 || text[1] != ':' || (text[0] != 'd' && text[0] != 'f') ||
            text.find('/', 2) != std::string::npos || text.substr(2) == "..") { error = EIO; break; }
        result[i] = strdup(text.c_str());
        if (!result[i]) { error = ENOMEM; break; }
    }
    env->DeleteLocalRef(data);
    if (error) { driveclub_android_free_list(result, n); return error; }
    *entries = result; *count = n;
    return 0;
}
extern "C" void driveclub_android_free_list(char **entries, size_t count) {
    for (size_t i = 0; i < count; ++i) std::free(entries[i]);
    std::free(entries);
}
extern "C" int driveclub_android_resolve(const char *path, char *out, size_t size) {
    std::string relative;
    if (int error = relative_path(path, relative)) return error;
    Env attached;
    JNIEnv *env = attached.get();
    if (!env || !files) return EIO;
    jstring name = env->NewStringUTF(relative.c_str());
    if (!name) return ENOMEM;
    auto value = static_cast<jstring>(env->CallObjectMethod(files, resolve_file, name));
    env->DeleteLocalRef(name);
    if (int error = exception_errno(env)) return error;
    if (!value) return ENOENT;
    const std::string result = utf(env, value);
    env->DeleteLocalRef(value);
    if (int error = exception_errno(env)) return error;
    if (result.size() >= size) return ENAMETOOLONG;
    std::memcpy(out, result.c_str(), result.size() + 1);
    return 0;
}

extern "C" JNIEXPORT jint JNICALL Java_org_driveclub_port_GameActivity_runNative(
        JNIEnv *env, jobject activity, jstring prepared_dir, jstring user_dir, jstring log_path, jstring aot_path,
        jobject provider, jobject surface, jboolean scene_vrs, jint fsr_mode, jboolean alternate_mirror_draws,
        jboolean original_shadow_culling, jboolean original_object_culling,
        jboolean adpf, jboolean recording_affinity,
        jint hint_fps, jint game_language, jstring profile_path) {
    if (started.exchange(true)) return EALREADY;
    const std::string prepared = utf(env, prepared_dir), user = utf(env, user_dir), log = utf(env, log_path);
    if (env->ExceptionCheck()) return ENOMEM;
    if (prepared.empty() || user.empty() || log.empty() || !surface) return EINVAL;
    const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) return errno;
    if (dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) { int error = errno; close(fd); return error; }
    if (fd > STDERR_FILENO) close(fd);
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    if (int error = configure_performance(prepared, fsr_mode)) {
        std::fprintf(stderr, "Android: configuração de desempenho ausente ou inválida (%d); "
                             "volte à garagem e prepare o jogo novamente.\n", error);
        return error;
    }
    const char* object_cull_scale = original_object_culling == JNI_TRUE ? "1" : "0.25";
    if (setenv("BB_ANDROID_SCENE_VRS", scene_vrs == JNI_TRUE ? "1" : "0", 1) ||
        setenv("BB_MIRROR_RATE", alternate_mirror_draws == JNI_TRUE ? "2" : "1", 1) ||
        setenv("BB_CULL_SCALE", object_cull_scale, 1) ||
        setenv("BB_CULL_SCALE_SHADOW", original_shadow_culling == JNI_TRUE ? "1" : "0.25", 1)) return errno;
    const auto target_fps = std::to_string(hint_fps > 0 ? hint_fps : 60);
    if (game_language < 0 || game_language > 20) return EINVAL;
    const auto language = std::to_string(game_language);
    if (setenv("BB_LANGUAGE", language.c_str(), 1)) return errno;
    const bool adpf_available = adpf == JNI_TRUE && BbAdpf::Supported();
    const bool fixed_affinity = recording_affinity == JNI_TRUE && !adpf_available;
    if (setenv("BB_ANDROID_ADPF", adpf_available ? "1" : "0", 1) ||
        setenv("BB_ANDROID_ADPF_FPS", target_fps.c_str(), 1) ||
        setenv("BB_ANDROID_RECORD_AFFINITY", fixed_affinity ? "1" : "0", 1))
        return errno;
#ifdef BB_ANDROID_PGO_CAPTURE
    const auto profile = utf(env, profile_path);
    if (env->ExceptionCheck() || profile.empty()) return EINVAL;
    if (setenv("BB_ANDROID_PGO_FILE", profile.c_str(), 1)) return errno;
#else
    (void)profile_path;
#endif
    std::printf("PERF_ADPF requested=%d supported=%d recording_affinity=%d\n",
                adpf == JNI_TRUE, adpf_available, fixed_affinity);
    std::printf("GPU_MIRROR rate=%d\n", alternate_mirror_draws == JNI_TRUE ? 2 : 1);
    std::printf("GPU_CULL object_scale=%s\n", object_cull_scale);
    std::printf("GPU_SHADOWS caster_cull_scale=%s\n", original_shadow_culling == JNI_TRUE ? "1" : "0.25");
    if (!driveclub_vk_is_configured()) {
        std::fprintf(stderr, "Android: driver Vulkan não configurado: %s\n", driveclub_vk_last_error());
        return EINVAL;
    }
    std::fprintf(stderr, "Android: driver Vulkan selecionado: %s\n", driveclub_vk_description());
    const long host_page_size = sysconf(_SC_PAGESIZE);
#ifdef DRIVECLUB_ANDROID_AOT
    const std::string aot = utf(env, aot_path);
    const std::string misses = log + ".aot-misses";
    if (aot.empty() || env->ExceptionCheck()) return EINVAL;
    if (setenv("BB_AOT", aot.c_str(), 1) != 0 ||
        setenv("BB_AOT_MISS_LOG", misses.c_str(), 1) != 0 ||
        setenv("BB_AOT_STATS", "1", 0) != 0 || setenv("BB_AOT_STATS_SEC", "5", 0) != 0) {
        return errno;
    }
    std::printf("Driveclub Android runtime: Bionic + ARM64 AOT local; TSO off; pid=%d page-size=%ld\n",
                getpid(), host_page_size);
#else
    (void)aot_path;
    std::printf("Driveclub Android runtime: ARM64 Bionic + FEX; pid=%d page-size=%ld\n", getpid(), host_page_size);
#endif
    if (host_page_size != 4096) {
        std::fprintf(stderr,
            "Android: este aparelho usa páginas de memória de %ld bytes. O renderizador do Driveclub "
            "ainda exige páginas de 4096 bytes; a execução foi interrompida antes de iniciar a GPU. "
            "Exporte este diagnóstico em Sistema > Diagnóstico.\n"
            "Android: unsupported host page size (%ld); GPU page tracking currently requires 4 KiB. "
            "ELF alignment compatibility does not imply runtime support for 16 KiB pages.\n",
            host_page_size, host_page_size);
        return ENOTSUP;
    }
    if (int error = initialize_files(env, provider)) return error;
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    if (!window) return EINVAL;
    bbgpu_android_set_window(window);
    ANativeWindow_release(window);
    std::error_code ec;
    std::filesystem::create_directories(user, ec);
    if (ec) return ec.value();
    if (chdir(prepared.c_str()) != 0) return errno;
    setenv("BB_GPU_USER_DIR", user.c_str(), 1);
    setenv("BB_CRASH_DIR", user.c_str(), 1);
    std::vector<std::string> args = {
        "Driveclub Android", prepared + "/work/prep/boot-linked.bin",
        "--content-profile", prepared + "/work/prep/content.bin",
        "--patches", prepared + "/work/prep/patches.bin",
        "--app0", prepared + "/update", "--user", user,
        "--timeout", "0"
    };
    std::vector<char *> argv;
    for (auto &arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    std::puts("Android: document trees mounted read-only; archive reads stay on the selected device storage.");
    ScreenshotBinding screenshot_binding(env);
    if (int error = screenshot_binding.initialize(activity)) {
        std::fprintf(stderr, "Android: screenshot policy bridge initialization failed (%d)\n", error);
        return error;
    }
    const int result = driveclub_runtime_main(static_cast<int>(args.size()), argv.data());
    std::fprintf(stderr, "Android: runtime returned %d\n", result);
    return result;
}

extern "C" JNIEXPORT void JNICALL Java_org_driveclub_port_GameActivity_adpfForegroundNative(
        JNIEnv*, jclass, jboolean foreground) {
    BbAdpf::SetForeground(foreground == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL Java_org_driveclub_port_GameActivity_savePgoNative(JNIEnv*, jclass) {
#ifdef BB_ANDROID_PGO_CAPTURE
    bbgpu_write_pgo();
#endif
}

extern "C" JNIEXPORT jint JNICALL Java_org_driveclub_port_GameActivity_graphicsCaptureNative(
    JNIEnv* env, jclass, jstring archive) {
    if (!archive) {
        return bbgpu_android_graphics_capture(nullptr);
    }
    const char* path = env->GetStringUTFChars(archive, nullptr);
    if (!path) {
        return 0;
    }
    const int accepted = bbgpu_android_graphics_capture(path);
    env->ReleaseStringUTFChars(archive, path);
    return accepted;
}

extern "C" JNIEXPORT void JNICALL
Java_org_driveclub_port_GameActivity_graphicsTrialNative(JNIEnv*, jclass, jint mode) {
    bbgpu_android_graphics_trial(mode);
}

extern "C" JNIEXPORT void JNICALL Java_org_driveclub_port_GameActivity_inputNative(
        JNIEnv *, jclass, jint buttons, jfloat lx, jfloat ly, jfloat rx, jfloat ry, jfloat l2, jfloat r2) {
    runtime_android_pad_update(static_cast<uint32_t>(buttons), lx, ly, rx, ry, l2, r2);
}

extern "C" JNIEXPORT jdoubleArray JNICALL Java_org_driveclub_port_GameActivity_performanceNative(
        JNIEnv* env, jclass, jboolean detailed) {
    BbGpuPerformance metrics{};
    bbgpu_performance_read(&metrics);
    const double hardware_gpu = detailed ? kgsl_gpu_percent() : -1;
    const double draw_load = detailed && hardware_gpu < 0 && metrics.state == 1
                                 ? bbgpu_draw_queue_load() : -1;
    const jdouble values[] = {
        2, static_cast<jdouble>(metrics.frame_count), metrics.fps, metrics.mean_frame_ms,
        metrics.frame_age_ms, static_cast<jdouble>(metrics.frame_width),
        static_cast<jdouble>(metrics.frame_height), static_cast<jdouble>(metrics.state),
        detailed ? resident_bytes() : -1,
        detailed ? game_cpu_percent() : -1,
        hardware_gpu >= 0 ? hardware_gpu : draw_load >= 0 ? draw_load * 100.0 : -1,
        draw_load >= 0 ? 1.0 : 0.0
    };
    const auto result = env->NewDoubleArray(12);
    if (result) env->SetDoubleArrayRegion(result, 0, 12, values);
    return result;
}
