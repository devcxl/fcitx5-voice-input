#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include <pulse/pulseaudio.h>

#include "capture/audio_capture.h"

namespace fcitx {

/// 基于 libpulse 异步 API（pa_threaded_mainloop + pa_context + pa_stream）的音频捕获。
///
/// 相比同步 pa_simple_read：
/// - 采集由 mainloop 线程事件驱动（OnStreamRead -> pa_stream_peek/drop），无阻塞读线程；
/// - Stop() 在 mainloop 锁内注销回调并断流/断连后调用 pa_threaded_mainloop_stop()，
///   可立即打断 poll() 并有界退出，避免设备挂起或音频服务静默时主线程无界阻塞（issue #95）；
/// - 严格遵循 libpulse 单锁线程契约，先停 mainloop 线程再释放资源（无跨线程 UAF，PR #17）；
/// - Start() 建连受 kConnectTimeout 约束，服务无响应时有界返回 false 以便回退 PipeWire。
class PulseAudioCapture : public AudioCapture {
public:
    static constexpr auto kConnectTimeout = std::chrono::milliseconds(2000);

    PulseAudioCapture();
    ~PulseAudioCapture() override;

    PulseAudioCapture(const PulseAudioCapture&) = delete;
    PulseAudioCapture& operator=(const PulseAudioCapture&) = delete;

    bool Start() override;
    void Stop() override;
    bool IsRunning() const override { return running_.load(std::memory_order_acquire); }
    const char* Name() const override { return "pulseaudio"; }

private:
    // 运行期 dlopen + dlsym 函数指针表。所有 pa_* 调用经由此表间接调用，
    // addon 无任何 pa_* 未定义符号——即使 Arch 构建的 DF_1_NOW (-z,now)
    // 强制立即绑定，addon 也能正常加载（见 PR #20）。
    struct PulseLib {
        void* handle = nullptr;
        // 从编译期头文件推导精确 ABI 签名，避免手写函数指针与上游 API 漂移。
        decltype(&::pa_threaded_mainloop_new) pa_threaded_mainloop_new = nullptr;
        decltype(&::pa_threaded_mainloop_free) pa_threaded_mainloop_free = nullptr;
        decltype(&::pa_threaded_mainloop_start) pa_threaded_mainloop_start = nullptr;
        decltype(&::pa_threaded_mainloop_stop) pa_threaded_mainloop_stop = nullptr;
        decltype(&::pa_threaded_mainloop_lock) pa_threaded_mainloop_lock = nullptr;
        decltype(&::pa_threaded_mainloop_unlock) pa_threaded_mainloop_unlock = nullptr;
        decltype(&::pa_threaded_mainloop_get_api) pa_threaded_mainloop_get_api = nullptr;
        decltype(&::pa_context_new) pa_context_new = nullptr;
        decltype(&::pa_context_unref) pa_context_unref = nullptr;
        decltype(&::pa_context_set_state_callback) pa_context_set_state_callback = nullptr;
        decltype(&::pa_context_connect) pa_context_connect = nullptr;
        decltype(&::pa_context_disconnect) pa_context_disconnect = nullptr;
        decltype(&::pa_context_get_state) pa_context_get_state = nullptr;
        decltype(&::pa_context_errno) pa_context_errno = nullptr;
        decltype(&::pa_stream_new) pa_stream_new = nullptr;
        decltype(&::pa_stream_unref) pa_stream_unref = nullptr;
        decltype(&::pa_stream_set_state_callback) pa_stream_set_state_callback = nullptr;
        decltype(&::pa_stream_set_read_callback) pa_stream_set_read_callback = nullptr;
        decltype(&::pa_stream_connect_record) pa_stream_connect_record = nullptr;
        decltype(&::pa_stream_disconnect) pa_stream_disconnect = nullptr;
        decltype(&::pa_stream_get_state) pa_stream_get_state = nullptr;
        decltype(&::pa_stream_peek) pa_stream_peek = nullptr;
        decltype(&::pa_stream_drop) pa_stream_drop = nullptr;
        decltype(&::pa_strerror) pa_strerror = nullptr;

        bool valid() const {
            return handle &&
                   pa_threaded_mainloop_new && pa_threaded_mainloop_free &&
                   pa_threaded_mainloop_start && pa_threaded_mainloop_stop &&
                   pa_threaded_mainloop_lock && pa_threaded_mainloop_unlock &&
                   pa_threaded_mainloop_get_api &&
                   pa_context_new && pa_context_unref &&
                   pa_context_set_state_callback && pa_context_connect &&
                   pa_context_disconnect && pa_context_get_state && pa_context_errno &&
                   pa_stream_new && pa_stream_unref &&
                   pa_stream_set_state_callback && pa_stream_set_read_callback &&
                   pa_stream_connect_record && pa_stream_disconnect &&
                   pa_stream_get_state && pa_stream_peek && pa_stream_drop &&
                   pa_strerror;
        }
    };

    static constexpr size_t kFrameBytes = kWindowSize * sizeof(int16_t);

    static void OnContextState(pa_context* context, void* userdata);
    static void OnStreamState(pa_stream* stream, void* userdata);
    static void OnStreamRead(pa_stream* stream, size_t nbytes, void* userdata);

    void HandleContextState(pa_context* context);
    void HandleStreamState(pa_stream* stream);
    void HandleStreamRead(pa_stream* stream);
    void ConsumeAudioBytes(const uint8_t* data, size_t nbytes, uint64_t epoch);

    bool LoadLib();
    void UnloadLib();
    void Cleanup();

    PulseLib pulse_;
    pa_threaded_mainloop* mainloop_ = nullptr;
    pa_context* context_ = nullptr;
    pa_stream* stream_ = nullptr;
    bool mainloopStarted_ = false;

    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};

    // 锁顺序不变量：mainloop_lock -> {stateMutex_, deliveryMutex_}。
    // 主线程等待建连时不持有 mainloop_lock，Stop() 持 mainloop_lock 时不拿 stateMutex_。
    std::mutex stateMutex_;
    std::condition_variable stateCv_;
    pa_context_state_t contextState_ = PA_CONTEXT_UNCONNECTED;
    pa_stream_state_t streamState_ = PA_STREAM_UNCONNECTED;

    // 仅由 mainloop 线程的 HandleStreamRead 访问，无须加锁。
    std::array<uint8_t, kFrameBytes> pendingBytes_{};
    size_t pendingByteCount_ = 0;
    uint64_t pendingEpoch_ = 0;
};

} // namespace fcitx
