#include "pulse_audio_capture.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <dlfcn.h>

#include <fcitx-utils/log.h>

namespace fcitx {
namespace {

// libpulse 运行时库候选 soname（按优先级）。当前所有主流发行版为 .so.0；
// 未来若 soname 变更，旧版本 addon 仍可尝试后续候选，任一成功即可用。
constexpr const char* kPulseLibCandidates[] = {
    "libpulse.so.0",
    "libpulse.so.1",
};

bool IsContextTerminal(pa_context_state_t state) {
    return state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED;
}

bool IsStreamTerminal(pa_stream_state_t state) {
    return state == PA_STREAM_FAILED || state == PA_STREAM_TERMINATED;
}

} // namespace

PulseAudioCapture::PulseAudioCapture() = default;

PulseAudioCapture::~PulseAudioCapture() { Stop(); }

// dlopen 加载 libpulse 并通过 dlsym 填充函数指针表。
// 返回 true 后所有 pa_* 调用均安全（经 pulse_ 间接调用，无未定义符号）；
// 失败则本后端不可用（Start 返回 false，由 pipeline 回退到其他后端），
// 不影响 addon 本体加载。
bool PulseAudioCapture::LoadLib() {
    if (pulse_.handle) return true;

    for (const char* soname : kPulseLibCandidates) {
        void* handle = dlopen(soname, RTLD_NOW | RTLD_GLOBAL);
        if (!handle) continue;

        PulseLib lib{};
        lib.handle = handle;
        const char* missingSymbol = nullptr;
#define PULSE_LOAD(sym)                                                               \
        do {                                                                          \
            lib.sym = reinterpret_cast<decltype(lib.sym)>(dlsym(handle, #sym));     \
            if (!lib.sym && !missingSymbol) {                                        \
                missingSymbol = #sym;                                                \
            }                                                                         \
        } while (false)
        PULSE_LOAD(pa_threaded_mainloop_new);
        PULSE_LOAD(pa_threaded_mainloop_free);
        PULSE_LOAD(pa_threaded_mainloop_start);
        PULSE_LOAD(pa_threaded_mainloop_stop);
        PULSE_LOAD(pa_threaded_mainloop_lock);
        PULSE_LOAD(pa_threaded_mainloop_unlock);
        PULSE_LOAD(pa_threaded_mainloop_get_api);
        PULSE_LOAD(pa_context_new);
        PULSE_LOAD(pa_context_unref);
        PULSE_LOAD(pa_context_set_state_callback);
        PULSE_LOAD(pa_context_connect);
        PULSE_LOAD(pa_context_disconnect);
        PULSE_LOAD(pa_context_get_state);
        PULSE_LOAD(pa_context_errno);
        PULSE_LOAD(pa_stream_new);
        PULSE_LOAD(pa_stream_unref);
        PULSE_LOAD(pa_stream_set_state_callback);
        PULSE_LOAD(pa_stream_set_read_callback);
        PULSE_LOAD(pa_stream_connect_record);
        PULSE_LOAD(pa_stream_disconnect);
        PULSE_LOAD(pa_stream_get_state);
        PULSE_LOAD(pa_stream_peek);
        PULSE_LOAD(pa_stream_drop);
        PULSE_LOAD(pa_strerror);
#undef PULSE_LOAD

        // 符号完整性校验：同名 soname 可能被错误实现/损坏库占用，
        // 任一入口缺失即拒绝，避免后续调用空指针崩溃。
        if (!lib.valid()) {
            FCITX_WARN() << "[voice-input:pulse] " << soname
                         << " loaded but required symbol missing: "
                         << (missingSymbol ? missingSymbol : "unknown");
            dlclose(handle);
            continue;
        }

        pulse_ = lib;
        FCITX_INFO() << "[voice-input:pulse] Runtime-loaded " << soname;
        return true;
    }

    FCITX_WARN() << "[voice-input:pulse] Failed to dlopen libpulse: "
                 << dlerror();
    return false;
}

void PulseAudioCapture::UnloadLib() {
    if (pulse_.handle) {
        dlclose(pulse_.handle);
        pulse_ = PulseLib{};
    }
}

bool PulseAudioCapture::Start() {
    if (running_.load(std::memory_order_acquire)) return true;

    // 容错：若前一次运行期因流/上下文失败将 running_ 置为 false 但尚未显式 Stop，
    // 先清理旧资源再重建。
    if (mainloop_ || context_ || stream_) {
        Cleanup();
    }

    if (!LoadLib()) return false;

    stopping_.store(false, std::memory_order_release);
    running_.store(false, std::memory_order_release);
    pendingByteCount_ = 0;
    pendingEpoch_ = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        contextState_ = PA_CONTEXT_UNCONNECTED;
        streamState_ = PA_STREAM_UNCONNECTED;
    }

    mainloop_ = pulse_.pa_threaded_mainloop_new();
    if (!mainloop_) {
        FCITX_ERROR() << "[voice-input:pulse] Failed to create pa_threaded_mainloop";
        Cleanup();
        return false;
    }

    pa_mainloop_api* api = pulse_.pa_threaded_mainloop_get_api(mainloop_);
    if (!api) {
        FCITX_ERROR() << "[voice-input:pulse] Failed to get pa_mainloop_api";
        Cleanup();
        return false;
    }

    // 应用身份保持 "fcitx5-voice-input"，以免破坏音频管理器已保存的按应用设备偏好（issue #54）。
    context_ = pulse_.pa_context_new(api, "fcitx5-voice-input");
    if (!context_) {
        FCITX_ERROR() << "[voice-input:pulse] Failed to create pa_context";
        Cleanup();
        return false;
    }

    pulse_.pa_context_set_state_callback(context_, &PulseAudioCapture::OnContextState, this);

    if (pulse_.pa_threaded_mainloop_start(mainloop_) < 0) {
        FCITX_ERROR() << "[voice-input:pulse] Failed to start pa_threaded_mainloop";
        Cleanup();
        return false;
    }
    mainloopStarted_ = true;

    const auto deadline = std::chrono::steady_clock::now() + kConnectTimeout;

    pulse_.pa_threaded_mainloop_lock(mainloop_);
    const int connectErr =
        pulse_.pa_context_connect(context_, nullptr, PA_CONTEXT_NOFLAGS, nullptr);
    const int contextErrno = connectErr < 0 ? pulse_.pa_context_errno(context_) : 0;
    pulse_.pa_threaded_mainloop_unlock(mainloop_);
    if (connectErr < 0) {
        FCITX_ERROR() << "[voice-input:pulse] Failed to connect context: "
                      << pulse_.pa_strerror(contextErrno);
        Cleanup();
        return false;
    }

    {
        std::unique_lock<std::mutex> lock(stateMutex_);
        const bool settled = stateCv_.wait_until(lock, deadline, [this] {
            return contextState_ == PA_CONTEXT_READY || IsContextTerminal(contextState_);
        });
        if (!settled || contextState_ != PA_CONTEXT_READY) {
            FCITX_ERROR() << "[voice-input:pulse] Context did not become ready"
                          << (settled ? " (failed/terminated)" : " (timed out)");
            lock.unlock();
            Cleanup();
            return false;
        }
    }

    pa_sample_spec sampleSpec{};
    sampleSpec.format = PA_SAMPLE_S16LE;
    sampleSpec.rate = 16000;
    sampleSpec.channels = 1;

    pa_buffer_attr bufferAttr{};
    bufferAttr.maxlength = static_cast<uint32_t>(-1);
    bufferAttr.tlength = static_cast<uint32_t>(-1);
    bufferAttr.prebuf = static_cast<uint32_t>(-1);
    bufferAttr.minreq = static_cast<uint32_t>(-1);
    bufferAttr.fragsize = static_cast<uint32_t>(kFrameBytes);

    pulse_.pa_threaded_mainloop_lock(mainloop_);
    // 流名保持 "voice input"，与既有设备恢复策略一致。
    stream_ = pulse_.pa_stream_new(context_, "voice input", &sampleSpec, nullptr);
    if (!stream_) {
        const int err = pulse_.pa_context_errno(context_);
        pulse_.pa_threaded_mainloop_unlock(mainloop_);
        FCITX_ERROR() << "[voice-input:pulse] Failed to create capture stream: "
                      << pulse_.pa_strerror(err);
        Cleanup();
        return false;
    }

    pulse_.pa_stream_set_state_callback(stream_, &PulseAudioCapture::OnStreamState, this);
    pulse_.pa_stream_set_read_callback(stream_, &PulseAudioCapture::OnStreamRead, this);

    // dev = nullptr 且不设 PA_STREAM_DONT_MOVE：把路由委托给音频服务与音频管理器，
    // 尊重默认源、按应用设备偏好及运行中移流（issue #54 / ADR-0004）。
    const int recordErr = pulse_.pa_stream_connect_record(
        stream_, nullptr, &bufferAttr, PA_STREAM_ADJUST_LATENCY);
    const int recordErrno = recordErr < 0 ? pulse_.pa_context_errno(context_) : 0;
    pulse_.pa_threaded_mainloop_unlock(mainloop_);
    if (recordErr < 0) {
        FCITX_ERROR() << "[voice-input:pulse] Failed to connect record stream: "
                      << pulse_.pa_strerror(recordErrno);
        Cleanup();
        return false;
    }

    {
        std::unique_lock<std::mutex> lock(stateMutex_);
        const bool settled = stateCv_.wait_until(lock, deadline, [this] {
            return streamState_ == PA_STREAM_READY ||
                   IsStreamTerminal(streamState_) ||
                   IsContextTerminal(contextState_);
        });
        if (!settled || streamState_ != PA_STREAM_READY ||
            IsContextTerminal(contextState_)) {
            FCITX_ERROR() << "[voice-input:pulse] Capture stream did not become ready"
                          << (settled ? " (failed/terminated)" : " (timed out)");
            lock.unlock();
            Cleanup();
            return false;
        }
    }

    if (!running_.load(std::memory_order_acquire)) {
        Cleanup();
        return false;
    }

    FCITX_INFO() << "[voice-input:pulse] Capture started (async libpulse, 16kHz mono int16, "
                 << kWindowSize
                 << " sample frames; routing managed by the audio service)";
    return true;
}

void PulseAudioCapture::Stop() {
    if (!running_.load(std::memory_order_acquire) &&
        !stream_ && !context_ && !mainloop_ && !pulse_.handle) {
        return;
    }

    Cleanup();
    FCITX_INFO() << "[voice-input:pulse] Capture stopped";
}

void PulseAudioCapture::Cleanup() {
    stopping_.store(true, std::memory_order_release);
    running_.store(false, std::memory_order_release);

    if (mainloop_) {
        if (mainloopStarted_) {
            pulse_.pa_threaded_mainloop_lock(mainloop_);
        }
        if (stream_) {
            pulse_.pa_stream_set_read_callback(stream_, nullptr, nullptr);
            pulse_.pa_stream_set_state_callback(stream_, nullptr, nullptr);
            pulse_.pa_stream_disconnect(stream_);
            pulse_.pa_stream_unref(stream_);
            stream_ = nullptr;
        }
        if (context_) {
            pulse_.pa_context_set_state_callback(context_, nullptr, nullptr);
            pulse_.pa_context_disconnect(context_);
            pulse_.pa_context_unref(context_);
            context_ = nullptr;
        }
        if (mainloopStarted_) {
            pulse_.pa_threaded_mainloop_unlock(mainloop_);
            // 通过 wakeup pipe 立即打断 poll() 并 join mainloop 线程；
            // 所有回调在此之前已注销且本调用返回后不会再访问 this，避免跨线程 free（PR #17）。
            pulse_.pa_threaded_mainloop_stop(mainloop_);
            mainloopStarted_ = false;
        }
        pulse_.pa_threaded_mainloop_free(mainloop_);
        mainloop_ = nullptr;
    }

    pendingByteCount_ = 0;
    pendingEpoch_ = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        contextState_ = PA_CONTEXT_UNCONNECTED;
        streamState_ = PA_STREAM_UNCONNECTED;
    }
    UnloadLib();
}

void PulseAudioCapture::OnContextState(pa_context* context, void* userdata) {
    auto* self = static_cast<PulseAudioCapture*>(userdata);
    if (self) self->HandleContextState(context);
}

void PulseAudioCapture::OnStreamState(pa_stream* stream, void* userdata) {
    auto* self = static_cast<PulseAudioCapture*>(userdata);
    if (self) self->HandleStreamState(stream);
}

void PulseAudioCapture::OnStreamRead(pa_stream* stream, size_t /*nbytes*/, void* userdata) {
    auto* self = static_cast<PulseAudioCapture*>(userdata);
    if (self) self->HandleStreamRead(stream);
}

void PulseAudioCapture::HandleContextState(pa_context* context) {
    const pa_context_state_t state = pulse_.pa_context_get_state(context);
    if (IsContextTerminal(state)) {
        if (running_.exchange(false, std::memory_order_acq_rel) &&
            !stopping_.load(std::memory_order_acquire)) {
            FCITX_ERROR() << "[voice-input:pulse] Context disconnected: "
                          << pulse_.pa_strerror(pulse_.pa_context_errno(context));
        }
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        contextState_ = state;
    }
    stateCv_.notify_all();
}

void PulseAudioCapture::HandleStreamState(pa_stream* stream) {
    const pa_stream_state_t state = pulse_.pa_stream_get_state(stream);
    if (state == PA_STREAM_READY) {
        if (!stopping_.load(std::memory_order_acquire)) {
            running_.store(true, std::memory_order_release);
        }
    } else if (IsStreamTerminal(state)) {
        if (running_.exchange(false, std::memory_order_acq_rel) &&
            !stopping_.load(std::memory_order_acquire)) {
            FCITX_ERROR() << "[voice-input:pulse] Stream terminated: "
                          << pulse_.pa_strerror(pulse_.pa_context_errno(context_));
        }
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        streamState_ = state;
    }
    stateCv_.notify_all();
}

void PulseAudioCapture::HandleStreamRead(pa_stream* stream) {
    if (stopping_.load(std::memory_order_acquire)) return;

    while (!stopping_.load(std::memory_order_acquire)) {
        const void* data = nullptr;
        size_t nbytes = 0;
        if (pulse_.pa_stream_peek(stream, &data, &nbytes) < 0) {
            if (!stopping_.load(std::memory_order_acquire)) {
                FCITX_ERROR() << "[voice-input:pulse] pa_stream_peek failed: "
                              << pulse_.pa_strerror(pulse_.pa_context_errno(context_));
            }
            running_.store(false, std::memory_order_release);
            break;
        }

        if (nbytes == 0) {
            // 队列为空时不得调用 pa_stream_drop()。
            break;
        }

        const auto epoch = DeliveryEpoch();
        if (epoch != pendingEpoch_) {
            // 暂停/恢复切换后清空未凑满的半帧，防止旧音频拼接到新周期。
            pendingByteCount_ = 0;
            pendingEpoch_ = epoch;
        }

        if (DeliveryEnabled(epoch)) {
            ConsumeAudioBytes(static_cast<const uint8_t*>(data), nbytes, epoch);
        }

        if (pulse_.pa_stream_drop(stream) < 0) {
            if (!stopping_.load(std::memory_order_acquire)) {
                FCITX_ERROR() << "[voice-input:pulse] pa_stream_drop failed: "
                              << pulse_.pa_strerror(pulse_.pa_context_errno(context_));
            }
            running_.store(false, std::memory_order_release);
            break;
        }
    }
}

void PulseAudioCapture::ConsumeAudioBytes(const uint8_t* data, size_t nbytes, uint64_t epoch) {
    size_t offset = 0;
    while (offset < nbytes) {
        const size_t copied = std::min(nbytes - offset, kFrameBytes - pendingByteCount_);
        if (data) {
            std::memcpy(pendingBytes_.data() + pendingByteCount_, data + offset, copied);
        } else {
            // pa_stream_peek 返回 data == nullptr && nbytes > 0 表示静音洞（hole）。
            std::memset(pendingBytes_.data() + pendingByteCount_, 0, copied);
        }
        pendingByteCount_ += copied;
        offset += copied;

        if (pendingByteCount_ == kFrameBytes) {
            AudioFrame frame;
            frame.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count();
            std::memcpy(frame.pcm.data(), pendingBytes_.data(), kFrameBytes);
            pendingByteCount_ = 0;
            DeliverFrame(std::move(frame), epoch);
        }
    }
}

} // namespace fcitx
