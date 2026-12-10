#include "prepare.h"
#include "vulkan_driver.h"
#include <jni.h>
#if defined(__aarch64__)
#include "guest_cpu.h"
// Take a strong reference to the backend, so the Android linker resolves the
// Driveclub call ABI (including floating-point arguments) when loading JNI.
extern "C" decltype(&guest_cpu_call_xmm) const driveclub_fex_call_xmm = guest_cpu_call_xmm;
#endif
#include <vulkan/vulkan.h>
#include <exception>
#include <stdexcept>
#include <string>

extern "C" JNIEXPORT jstring JNICALL
Java_org_driveclub_port_PortActivity_probeGraphics(JNIEnv* env, jclass) {
    return env->NewStringUTF(driveclub_vk_probe());
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_driveclub_port_PortActivity_inspect(JNIEnv* env, jclass, jbyteArray bytes) {
    std::vector<uint8_t> data(env->GetArrayLength(bytes));
    if (!data.empty()) {
        env->GetByteArrayRegion(bytes, 0, data.size(), reinterpret_cast<jbyte*>(data.data()));
        if (env->ExceptionCheck()) return nullptr;
    }
    const char* result = "Metadados inválidos ou sem TITLE_ID.";
    switch (InspectUpdateMetadata(data)) {
        case UpdateMetadata::driveclub_128:
        case UpdateMetadata::other_version: result = "Driveclub identificado. A preparação verifica a versão no eboot.bin."; break;
        case UpdateMetadata::other_title: result = "O título indicado pelo SFO não é uma edição compatível de Driveclub."; break;
        case UpdateMetadata::invalid: break;
    }
    return env->NewStringUTF(result);
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_driveclub_port_LocalGame_sfoTitleNative(JNIEnv* env, jclass, jstring path) {
    const char* raw = env->GetStringUTFChars(path, nullptr);
    if (!raw) return nullptr;
    const std::string title = SfoField(raw, "TITLE_ID");
    env->ReleaseStringUTFChars(path, raw);
    return env->NewStringUTF(title.c_str());
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_driveclub_port_LocalGame_ebootBuildNative(JNIEnv* env, jclass, jstring path) {
    const char* raw = env->GetStringUTFChars(path, nullptr);
    if (!raw) return nullptr;
    std::filesystem::path executable(raw);
    env->ReleaseStringUTFChars(path, raw);
    try {
        return env->NewStringUTF(DriveclubEbootBuild(executable).c_str());
    } catch (const std::exception& error) {
        if (!env->ExceptionCheck()) env->ThrowNew(env->FindClass("java/io/IOException"), error.what());
        return nullptr;
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_driveclub_port_LocalGame_prepareNative(JNIEnv* env, jclass, jstring path,
        jint frame_mode, jint internal_height, jint output_height, jboolean disable_motion_blur,
        jint variable_fps_limit, jboolean disable_photomode_processing, jboolean free_photomode_camera,
        jint graphics_patches, jobject progress) {
    const char* raw = env->GetStringUTFChars(path, nullptr);
    if (!raw) return nullptr;
    std::filesystem::path root(raw);
    env->ReleaseStringUTFChars(path, raw);
    jmethodID update = nullptr;
    if (progress) {
        jclass cls = env->GetObjectClass(progress);
        if (!cls || env->ExceptionCheck()) return nullptr;
        update = env->GetMethodID(cls, "update", "(ILjava/lang/String;)V");
        env->DeleteLocalRef(cls);
        if (!update || env->ExceptionCheck()) return nullptr;
    }
    try {
        if (disable_motion_blur != JNI_FALSE && disable_motion_blur != JNI_TRUE)
            throw std::runtime_error("Opção inválida de motion blur/profundidade de campo");
        if ((disable_photomode_processing != JNI_FALSE && disable_photomode_processing != JNI_TRUE) ||
            (free_photomode_camera != JNI_FALSE && free_photomode_camera != JNI_TRUE))
            throw std::runtime_error("Opção inválida do modo foto");
        PreparePatchOptions options{frame_mode, internal_height, output_height, disable_motion_blur == JNI_TRUE,
                variable_fps_limit, disable_photomode_processing == JNI_TRUE, free_photomode_camera == JNI_TRUE};
        options.graphics_patches = graphics_patches;
#ifdef DRIVECLUB_ANDROID_AOT
        options.native_aot = true;
#endif
        const auto error = PrepareGame(root / "update", root / "base", root / "work",
                root / "patches.xml", false, [&](int percent, const std::string& message) {
                    if (!progress) return;
                    jstring text = env->NewStringUTF(message.c_str());
                    if (!text) throw std::runtime_error("Falha ao comunicar progresso da preparação");
                    env->CallVoidMethod(progress, update, percent, text);
                    env->DeleteLocalRef(text);
                    if (env->ExceptionCheck()) throw std::runtime_error("Preparação interrompida");
                }, &options);
        if (env->ExceptionCheck()) return nullptr;
        return env->NewStringUTF(error.c_str());
    } catch (const std::exception& error) {
        if (env->ExceptionCheck()) return nullptr;
        return env->NewStringUTF(error.what());
    } catch (...) {
        if (env->ExceptionCheck()) return nullptr;
        return env->NewStringUTF("Falha nativa durante a preparação local");
    }
}
