#include "pipeline.h"

#include <fcitx-utils/log.h>
#include <chrono>
#include <thread>

#ifdef HAVE_PIPEWIRE
#include "capture/pipewire_capture.h"
#endif
#ifdef HAVE_PULSEAUDIO
#include "capture/pulse_audio_capture.h"
#endif
#include "llm/llm_client.h"
#include "utils/pcm_convert.h"
#include "utils/timing.h"

using namespace std::chrono_literals;

namespace fcitx {

namespace {

// Init 与 SetConfig 共用的 VAD 参数映射；两者必须保持一致。
VADWorker::Config MakeVadConfig(const VoiceInputConfig& config) {
    VADWorker::Config vadConfig;
    vadConfig.speechThreshold =
        static_cast<float>(config.vadThreshold.value()) / 100.0f;
    vadConfig.silenceThreshold = vadConfig.speechThreshold * 0.7f;
    vadConfig.endSilenceMs = config.silenceThresholdMs.value();
    vadConfig.startFrames = config.startFrames.value();
    vadConfig.preRollMs = config.preRollMs.value();
    vadConfig.minSpeechMs = config.minSpeechMs.value();
    vadConfig.maxSpeechMs = config.maxSpeechMs.value();
    return vadConfig;
}

bool StartCaptureWithTiming(AudioCapture& capture) {
    FCITX_DEBUG() << "[voice-input:timing] stage=capture.start backend=" << capture.Name()
                  << " event=begin";
    const auto start = Clock::now();
    const bool success = capture.Start();
    FCITX_DEBUG() << "[voice-input:timing] stage=capture.start backend=" << capture.Name()
                  << " event=end elapsed_ms=" << Milliseconds(start) << " success=" << success;
    return success;
}

void StopCaptureWithTiming(AudioCapture& capture) {
    FCITX_DEBUG() << "[voice-input:timing] stage=capture.stop backend=" << capture.Name()
                  << " event=begin";
    const auto start = Clock::now();
    capture.Stop();
    FCITX_DEBUG() << "[voice-input:timing] stage=capture.stop backend=" << capture.Name()
                  << " event=end elapsed_ms=" << Milliseconds(start);
}

} // namespace

Pipeline::Pipeline()
    : vadWorker_(std::make_unique<VADWorker>())
    , reaper_(std::make_unique<SessionReaper>())
    , results_(std::make_shared<ResultCoordinator>()) {}

Pipeline::~Pipeline() {
    Abort();
}

void Pipeline::Init(const VoiceInputConfig& config) {
    FCITX_INFO() << "[voice-input] Init:"
                 << " vadThreshold=" << config.vadThreshold.value()
                 << "% silenceThresholdMs=" << config.silenceThresholdMs.value()
                 << " startFrames=" << config.startFrames.value()
                 << " preRollMs=" << config.preRollMs.value()
                 << " minSpeechMs=" << config.minSpeechMs.value()
                 << " maxSpeechMs=" << config.maxSpeechMs.value();

    vadWorker_->SetConfig(MakeVadConfig(config));
    vadWorker_->SetFrameQueue(&frameQueue_);
    vadWorker_->SetSpeechEventQueue(&speechEventQueue_);
}

void Pipeline::SetConfig(const VoiceInputConfig& config) {
    vadWorker_->SetConfig(MakeVadConfig(config));
}

void Pipeline::SetLLMClient(std::unique_ptr<LLMClient> client) {
    results_->SetLLMClient(std::shared_ptr<LLMClient>(std::move(client)));
}

void Pipeline::SetLLMStream(bool stream) {
    results_->SetLLMStream(stream);
}

void Pipeline::SetAsrEngine(std::unique_ptr<AsrEngine> engine) {
    std::shared_ptr<AsrEngine> enginePtr = std::move(engine);
    if (enginePtr) {
        auto results = results_;
        enginePtr->SetResultCallback(
            [results](const std::string& text, bool isFinal, uint64_t sid) {
                results->HandleAsrResult(text, isFinal, sid);
            });
        enginePtr->SetErrorCallback(
            [](const std::string& error) {
                FCITX_ERROR() << "[voice-input] ASR error: " << error;
            });
    }

    std::shared_ptr<AsrEngine> previousEngine;
    std::shared_ptr<AsrSession> previousSession;
    {
        std::lock_guard<std::mutex> lock(engineMutex_);
        results_->SkipAllSessions();
        // 引擎替换必须同时摘除 dispatcher 持有的旧会话：
        // 否则旧会话仍会继续接收后续语音帧，直到 End/下次 Begin。
        if (activeSession_) {
            previousSession = std::move(activeSession_);
            activeSessionId_ = 0;
            pendingAsrAudio_.clear();
        }
        previousEngine = std::move(asrEngine_);
        asrEngine_ = std::move(enginePtr);
    }
    if (previousSession) {
        previousSession->Cancel();
        reaper_->Add(std::move(previousSession));
    }
    if (previousEngine) previousEngine->CancelAllSessions();
}

void Pipeline::SetResultCallback(ResultCallback cb) {
    results_->SetResultCallback(std::move(cb));
}

void Pipeline::SetVadStatusCallback(VADWorker::VadStatusCallback cb) {
    vadWorker_->SetVadStatusCallback(std::move(cb));
}

void Pipeline::RotateGeneration(uint64_t gen) {
    // 与 dispatcher 的 Begin 互斥：保证新会话不会在代次切换的中途注册。
    std::lock_guard<std::mutex> lock(engineMutex_);
    generation_.store(gen);
    results_->RotateGeneration(utteranceCounter_.load() + 1, gen);
}

void Pipeline::Start() {
    const auto start = Clock::now();
    FCITX_DEBUG() << "[voice-input:timing] stage=pipeline.start event=begin";
    if (running_) {
        results_->Start(utteranceCounter_.load() + 1, generation_.load());
        FCITX_DEBUG() << "[voice-input:timing] stage=pipeline.start event=end already_running=1 total_ms="
                      << Milliseconds(start);
        return;
    }

    if (!asrEngine_) {
        FCITX_ERROR() << "[voice-input] No ASR engine configured";
        FCITX_DEBUG() << "[voice-input:timing] stage=pipeline.start event=end success=0 reason=asr total_ms="
                      << Milliseconds(start);
        return;
    }

    // A retained stream may have died while the input context was unfocused.
    if (capture_ && !capture_->IsRunning()) {
        StopCaptureWithTiming(*capture_);
        capture_.reset();
    }
    if (!capture_ && !StartCapture()) {
        FCITX_DEBUG() << "[voice-input:timing] stage=pipeline.start event=end success=0 reason=capture total_ms="
                      << Milliseconds(start);
        return;
    }
    const auto captureDone = Clock::now();
    frameQueue_.Clear();
    speechEventQueue_.Clear();
    // 复用上一次 Pause() 停止的分发队列；Clear 已保证不重放暂停期残留事件。
    speechEventQueue_.Resume();

    results_->Start(utteranceCounter_.load() + 1, generation_.load());

    FCITX_DEBUG() << "[voice-input:timing] stage=vad.start event=begin";
    const auto vadStart = Clock::now();
    vadWorker_->Start();
    const auto vadDone = Clock::now();
    FCITX_DEBUG() << "[voice-input:timing] stage=vad.start event=end elapsed_ms="
                  << Milliseconds(vadStart, vadDone) << " success=" << vadWorker_->IsRunning();
    if (!vadWorker_->IsRunning()) {
        // VAD 初始化失败（如模型缺失）：回滚 capture，避免无消费者推帧
        FCITX_ERROR() << "[voice-input] VAD failed to start, aborting";
        Stop();
        FCITX_DEBUG() << "[voice-input:timing] stage=pipeline.start event=end success=0 reason=vad total_ms="
                      << Milliseconds(start);
        return;
    }

    running_ = true;
    asrThread_ = std::make_unique<std::thread>(&Pipeline::AsrDispatcherLoop, this);
    capture_->SetDeliveryEnabled(true);

    FCITX_INFO() << "[voice-input] Pipeline started";
    FCITX_DEBUG() << "[voice-input:timing] stage=pipeline.start event=end capture_prepare_ms="
                  << Milliseconds(start, captureDone) << " vad_ms=" << Milliseconds(vadStart, vadDone)
                  << " total_ms=" << Milliseconds(start) << " success=1";
}

bool Pipeline::IsCapturing() const {
    return capture_ && capture_->IsRunning();
}

void Pipeline::Pause() {
    const auto start = Clock::now();
    FCITX_DEBUG() << "[voice-input:timing] stage=pipeline.pause event=begin";
    // Close the frame gate first. An in-flight read cannot enqueue after this
    // returns, even across a rapid pause/resume (capture delivery epoch).
    if (capture_) capture_->SetDeliveryEnabled(false);
    const bool wasRunning = running_.exchange(false);
    // 唤醒可能有界等待中的分发线程：WaitPop 收到 Stop 后立即返回，
    // 循环据 running_ 退出，无需等满 500ms 超时。
    speechEventQueue_.Stop();
    const auto gateDone = Clock::now();
    results_->Pause(utteranceCounter_.load() + 1);
    const auto resultsDone = Clock::now();
    FCITX_DEBUG() << "[voice-input:timing] stage=vad.stop event=begin";
    vadWorker_->Stop();
    const auto vadDone = Clock::now();
    FCITX_DEBUG() << "[voice-input:timing] stage=vad.stop event=end elapsed_ms="
                  << Milliseconds(resultsDone, vadDone);

    FCITX_DEBUG() << "[voice-input:timing] stage=dispatcher.stop event=begin";
    const auto dispatcherStart = Clock::now();
    if (asrThread_ && asrThread_->joinable()) {
        asrThread_->join();
        asrThread_.reset();
    }
    const auto dispatcherDone = Clock::now();
    FCITX_DEBUG() << "[voice-input:timing] stage=dispatcher.stop event=end elapsed_ms="
                  << Milliseconds(dispatcherStart, dispatcherDone);

    // Dispatcher ownership ends at join. Do not race FeedAudio/End with the
    // control thread's cancellation or pending audio cleanup.
    if (activeSession_) {
        activeSession_->Cancel();
        reaper_->Add(std::move(activeSession_));
        activeSessionId_ = 0;
    }

    // Cancel all engine sessions (old ones will be cleaned by reaper)
    std::shared_ptr<AsrEngine> engine;
    {
        std::lock_guard<std::mutex> lock(engineMutex_);
        engine = asrEngine_;
    }
    if (engine) {
        engine->CancelAllSessions();
    }

    pendingAsrAudio_.clear();
    frameQueue_.Clear();
    speechEventQueue_.Clear();
    if (wasRunning) FCITX_INFO() << "[voice-input] Recognition paused; capture retained";
    FCITX_DEBUG() << "[voice-input:timing] stage=pipeline.pause event=end gate_ms="
                  << Milliseconds(start, gateDone) << " results_ms=" << Milliseconds(gateDone, resultsDone)
                  << " vad_ms=" << Milliseconds(resultsDone, vadDone)
                  << " dispatcher_ms=" << Milliseconds(dispatcherStart, dispatcherDone)
                  << " cleanup_ms=" << Milliseconds(dispatcherDone)
                  << " total_ms=" << Milliseconds(start);
}

void Pipeline::Stop() {
    Pause();
    if (capture_) {
        StopCaptureWithTiming(*capture_);
        capture_.reset();
    }
}

void Pipeline::Abort() {
    results_->Close(utteranceCounter_.load() + 1);
    Stop();
}

bool Pipeline::StartCapture() {
#ifdef HAVE_PULSEAUDIO
    capture_ = std::make_unique<PulseAudioCapture>();
    capture_->SetFrameQueue(&frameQueue_);
    capture_->SetDeliveryEnabled(false);

    if (StartCaptureWithTiming(*capture_)) {
        FCITX_INFO() << "[voice-input] Capture: " << capture_->Name();
        return true;
    }

    FCITX_WARN() << "[voice-input] PulseAudio failed, falling back to PipeWire";
    capture_.reset();
#endif

#ifdef HAVE_PIPEWIRE
    capture_ = std::make_unique<PipeWireCapture>();
    capture_->SetFrameQueue(&frameQueue_);
    capture_->SetDeliveryEnabled(false);

    if (StartCaptureWithTiming(*capture_)) {
        FCITX_INFO() << "[voice-input] Capture: " << capture_->Name();
        return true;
    }

    FCITX_ERROR() << "[voice-input] PipeWire failed to start";
    capture_.reset();
#endif

#if !defined(HAVE_PULSEAUDIO) && !defined(HAVE_PIPEWIRE)
    // CMake 已保证至少编译一个后端，此处仅作防御
    FCITX_ERROR() << "[voice-input] No capture backend compiled in";
#endif
    return false;
}

void Pipeline::AsrDispatcherLoop() {
    // 保序闸门兜底：被阻塞的语音段此后可能不再有任何回调，因此需要定时
    // 检查停滞并放行，避免单段故障把后续所有结果永久扣住（issue #43）。
    // WaitPop 最长阻塞 500ms，空闲时同样保持这一检查节奏；Pause() 通过
    // speechEventQueue_.Stop() 唤醒等待，本循环随即按 running_ 退出。
    static constexpr auto kStaleCheckInterval = 500ms;
    auto lastStaleCheck = Clock::now();

    while (running_) {
        SpeechEvent ev;
        const bool haveEvent = speechEventQueue_.WaitPop(ev, kStaleCheckInterval);
        if (!running_) break;

        // 每次唤醒（事件或超时）都检查一次停滞放行的时间窗口。
        const auto now = Clock::now();
        if (now - lastStaleCheck >= kStaleCheckInterval) {
            lastStaleCheck = now;
            results_->ExpireStale();
        }
        if (!haveEvent) continue;

        switch (ev.type) {
        case SpeechEventType::Begin: {
            // 持锁到 session 映射建立与 worker 启动完成，避免热更新丢失终态。
            std::unique_lock<std::mutex> engineLock(engineMutex_);
            if (!running_) break;
            std::shared_ptr<AsrEngine> engine = asrEngine_;
            if (!engine) break;
            // Cancel current session if still active
            if (activeSession_) {
                results_->SkipSession(activeSessionId_);
                activeSession_->Cancel();
                reaper_->Add(std::move(activeSession_));
                activeSessionId_ = 0;
            }

            const uint64_t utteranceId = ++utteranceCounter_;
            // Start new session
            auto start = engine->StartSession();
            if (start.cancelledSessionId) {
                FCITX_WARN() << "[voice-input:asr] Too many sessions, skip "
                             << "session=" << *start.cancelledSessionId;
                results_->SkipSession(*start.cancelledSessionId);
            }
            activeSession_ = std::move(start.session);
            if (activeSession_) {
                activeSessionId_ = activeSession_->GetState()->sessionId;
                if (activeSession_->GetState()->finished) {
                    FCITX_WARN() << "[voice-input:asr] Begin failed: session="
                                 << activeSessionId_ << " already finished";
                    activeSession_.reset();
                    activeSessionId_ = 0;
                    results_->SkipUtterance(utteranceId);
                } else {
                    results_->RegisterSession(
                        activeSessionId_, {generation_.load(), utteranceId});
                    activeSession_->StartWorker();
                    FCITX_DEBUG() << "[voice-input:asr] Begin -> session="
                                 << activeSessionId_
                                 << " uid=" << utteranceId
                                 << " gen=" << generation_.load();
                }
            } else {
                FCITX_ERROR() << "[voice-input:asr] Begin failed: no ASR session";
                results_->SkipUtterance(utteranceId);
            }
            pendingAsrAudio_.clear();
            break;
        }

        case SpeechEventType::Audio: {
            // 与 SetAsrEngine 互斥：引擎替换摘除旧会话后不得再喂入新音频。
            std::lock_guard<std::mutex> engineLock(engineMutex_);
            if (!activeSession_ || ev.pcm.empty()) break;

            pendingAsrAudio_.reserve(pendingAsrAudio_.size() + ev.pcm.size());
            for (int16_t sample : ev.pcm) {
                pendingAsrAudio_.push_back(Int16ToFloat(sample));
            }

            // Batch to ~200ms chunks
            static constexpr int kChunkSamples = kSampleRate * 200 / 1000;
            if (pendingAsrAudio_.size() >= static_cast<size_t>(kChunkSamples)) {
                activeSession_->FeedAudio(
                    pendingAsrAudio_.data(), pendingAsrAudio_.size());
                pendingAsrAudio_.clear();
            }
            break;
        }

        case SpeechEventType::End: {
            std::lock_guard<std::mutex> engineLock(engineMutex_);
            if (activeSession_) {
                if (!pendingAsrAudio_.empty()) {
                    activeSession_->FeedAudio(
                        pendingAsrAudio_.data(), pendingAsrAudio_.size());
                    pendingAsrAudio_.clear();
                }
                activeSession_->End();
                FCITX_DEBUG() << "[voice-input:asr] End -> session="
                             << activeSessionId_;
                reaper_->Add(std::move(activeSession_));
                activeSessionId_ = 0;
            }
            break;
        }

        case SpeechEventType::Cancel: {
            std::lock_guard<std::mutex> engineLock(engineMutex_);
            if (activeSession_) {
                results_->SkipSession(activeSessionId_);
                activeSession_->Cancel();
                FCITX_DEBUG() << "[voice-input:asr] Cancel -> session="
                             << activeSessionId_;
                reaper_->Add(std::move(activeSession_));
                activeSessionId_ = 0;
            }
            pendingAsrAudio_.clear();
            break;
        }
        }
    }
}

} // namespace fcitx
