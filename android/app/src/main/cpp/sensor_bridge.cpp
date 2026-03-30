/// @file sensor_bridge.cpp
/// @brief JNI bridge: Kotlin SensorBridge <-> C++ sensor_node lifecycle.
///
/// Exposes start/stop/status to the Android app. The sensor_node runs
/// on its own thread, sending multicast UDP and receiving NACKs/ACKs.

#include <jni.h>
#include <android/log.h>
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>

#include <atomic>
#include <csignal>
#include <cstring>
#include <memory>
#include <thread>
#include <unistd.h>

#include "protocol.hpp"
#include "sensor_node.hpp"

#define LOG_TAG "ThetisSensor"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

// Global state (single sensor node per app instance)
std::atomic<bool>       g_running{false};
std::atomic<uint32_t>   g_packets_sent{0};
std::thread             g_thread;
demo::sensor_node*      g_node{nullptr};
demo::sensor_config     g_config{};

// Redirect stderr to Android logcat so sensor_node fprintf output is visible
void redirect_stderr_to_logcat() {
    int pipefd[2];
    if (pipe(pipefd) == -1) return;
    dup2(pipefd[1], STDERR_FILENO);
    close(pipefd[1]);

    std::thread([fd = pipefd[0]]() {
        char buf[512];
        while (true) {
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            if (n <= 0) break;
            buf[n] = '\0';
            // Strip trailing newline for logcat
            if (n > 0 && buf[n-1] == '\n') buf[n-1] = '\0';
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "%s", buf);
        }
        close(fd);
    }).detach();
}

void sensor_thread_func() {
    LOGI("sensor thread started (id=%u, type=%u, mcast=%s:%u)",
         g_config.node_id, static_cast<unsigned>(g_config.type),
         g_config.mcast_group, g_config.mcast_port);

    // Ignore SIGPIPE (broken pipe from stderr redirect can deliver this)
    std::signal(SIGPIPE, SIG_IGN);

    // Heap-allocate: sensor_node contains a 1024-entry × 1.4 KB ring buffer
    // (~1.4 MB) which overflows the default 1 MB Android thread stack.
    auto node = std::make_unique<demo::sensor_node>(g_config);
    g_node = node.get();
    g_running.store(true, std::memory_order_release);

    int rc = node->run();

    g_running.store(false, std::memory_order_release);
    g_node = nullptr;
    LOGI("sensor thread exited (rc=%d)", rc);
}

} // anonymous namespace

extern "C" {

// ── Start sensor node ───────────────────────────────────────────────────────

JNIEXPORT jboolean JNICALL
Java_com_thetis_sensor_SensorBridge_nativeStart(
    JNIEnv* env, jobject /* this */,
    jint nodeId, jint sensorType,
    jstring mcastGroup, jint mcastPort,
    jint feedbackPort, jdouble initialRate,
    jobject assetManager)
{
    if (g_running.load(std::memory_order_acquire)) {
        LOGE("sensor already running");
        return JNI_FALSE;
    }

    // Redirect stderr → logcat (one-time setup)
    static bool redirected = false;
    if (!redirected) {
        redirect_stderr_to_logcat();
        redirected = true;
    }

    // Extract multicast group string
    const char* group_cstr = env->GetStringUTFChars(mcastGroup, nullptr);
    if (!group_cstr) return JNI_FALSE;

    // Copy to static buffer (JNI string is temporary)
    static char group_buf[64];
    std::strncpy(group_buf, group_cstr, sizeof(group_buf) - 1);
    group_buf[sizeof(group_buf) - 1] = '\0';
    env->ReleaseStringUTFChars(mcastGroup, group_cstr);

    g_config.node_id         = static_cast<uint8_t>(nodeId);
    g_config.type            = static_cast<demo::sensor_type>(sensorType);
    g_config.mcast_group     = group_buf;
    g_config.mcast_port      = static_cast<uint16_t>(mcastPort);
    g_config.feedback_port   = static_cast<uint16_t>(feedbackPort);
    g_config.initial_rate    = initialRate;
    g_config.use_real_camera = (g_config.type == demo::sensor_type::camera);
    g_config.use_real_audio  = (g_config.type == demo::sensor_type::audio);

    // Enable ML detector for camera mode
    if (g_config.type == demo::sensor_type::camera && assetManager) {
        g_config.use_ml = true;
        // AAssetManager has process lifetime, safe to store raw pointer
        g_config.asset_manager = AAssetManager_fromJava(env, assetManager);
        LOGI("ML detector enabled (NCNN)");
    }

    // Launch sensor thread
    if (g_thread.joinable()) g_thread.join();
    g_thread = std::thread(sensor_thread_func);

    LOGI("sensor start requested");
    return JNI_TRUE;
}

// ── Stop sensor node ────────────────────────────────────────────────────────

JNIEXPORT void JNICALL
Java_com_thetis_sensor_SensorBridge_nativeStop(
    JNIEnv* /* env */, jobject /* this */)
{
    if (g_node) {
        LOGI("stopping sensor...");
        g_node->stop();
    }
    if (g_thread.joinable()) {
        g_thread.join();
    }
    LOGI("sensor stopped");
}

// ── Push a camera frame ──────────────────────────────────────────────────────

JNIEXPORT jboolean JNICALL
Java_com_thetis_sensor_SensorBridge_nativePushFrame(
    JNIEnv* env, jobject /* this */,
    jbyteArray jpegData)
{
    if (!g_running.load(std::memory_order_acquire) || !g_node)
        return JNI_FALSE;

    jsize len = env->GetArrayLength(jpegData);
    if (len <= 0 || len > 300000)  // reject > 300 KB frames
        return JNI_FALSE;

    jbyte* data = env->GetByteArrayElements(jpegData, nullptr);
    if (!data) return JNI_FALSE;

    bool ok = g_node->push_camera_frame(
        reinterpret_cast<const uint8_t*>(data),
        static_cast<std::size_t>(len));

    env->ReleaseByteArrayElements(jpegData, data, JNI_ABORT);
    return ok ? JNI_TRUE : JNI_FALSE;
}

// ── Push an audio buffer ─────────────────────────────────────────────────────

JNIEXPORT jboolean JNICALL
Java_com_thetis_sensor_SensorBridge_nativePushAudio(
    JNIEnv* env, jobject /* this */,
    jbyteArray pcmData)
{
    if (!g_running.load(std::memory_order_acquire) || !g_node)
        return JNI_FALSE;

    jsize len = env->GetArrayLength(pcmData);
    if (len <= 0 || len > 64000)  // reject > 64 KB audio buffers
        return JNI_FALSE;

    jbyte* data = env->GetByteArrayElements(pcmData, nullptr);
    if (!data) return JNI_FALSE;

    bool ok = g_node->push_audio_frame(
        reinterpret_cast<const uint8_t*>(data),
        static_cast<std::size_t>(len));

    env->ReleaseByteArrayElements(pcmData, data, JNI_ABORT);
    return ok ? JNI_TRUE : JNI_FALSE;
}

// ── Check if running ────────────────────────────────────────────────────────

JNIEXPORT jboolean JNICALL
Java_com_thetis_sensor_SensorBridge_nativeIsRunning(
    JNIEnv* /* env */, jobject /* this */)
{
    return g_running.load(std::memory_order_acquire) ? JNI_TRUE : JNI_FALSE;
}

} // extern "C"
