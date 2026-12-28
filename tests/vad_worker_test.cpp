// VADWorker 分段时长/边界回归测试（issue #124）。
//
// 不加载真实 Silero 模型：用测试内的假 SileroVad 按脚本返回每帧语音概率，
// 覆盖 pre-roll 不计入时长、短语音 Cancel、MaxSpeechMs 截断（含尾静音）、
// pre-roll 未满时的 Begin 时间戳与非法配置 clamp。

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

#include "types.h"
#include "vad/silero_vad.h"
#include "vad/vad.h"

namespace {

using namespace std::chrono_literals;

std::mutex gPredictMutex;
std::deque<float> gProbabilities;
std::atomic<int> gResets{0};

void SetProbabilities(const std::vector<float>& probabilities) {
    std::lock_guard<std::mutex> lock(gPredictMutex);
    gProbabilities.assign(probabilities.begin(), probabilities.end());
    gResets = 0;
}

} // namespace

namespace fcitx {

SileroVad::SileroVad(const std::string& modelPath) : ready_(true) {
    (void)modelPath;
}

SileroVad::~SileroVad() = default;

float SileroVad::Predict(const int16_t* pcm, size_t samples) {
    (void)pcm;
    (void)samples;
    std::lock_guard<std::mutex> lock(gPredictMutex);
    if (gProbabilities.empty()) return 0.0f;
    float probability = gProbabilities.front();
    gProbabilities.pop_front();
    return probability;
}

void SileroVad::Reset() { gResets.fetch_add(1); }

} // namespace fcitx

namespace {

using fcitx::AudioFrame;
using fcitx::kWindowSize;
using fcitx::SpeechEvent;
using fcitx::SpeechEventType;
using fcitx::VADWorker;

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << message << '\n';
    return condition;
}

AudioFrame MakeFrame(int64_t timestampMs) {
    AudioFrame frame;
    frame.timestamp_ms = timestampMs;
    return frame;
}

// 运行一次脚本化会话，返回收集到的事件与收集是否在超时前遇到终态事件。
struct RunResult {
    std::vector<SpeechEvent> events;
    bool terminal = false;
};

RunResult RunScenario(const VADWorker::Config& config,
                      const std::vector<AudioFrame>& frames,
                      const std::vector<float>& probabilities) {
    SetProbabilities(probabilities);
    ::ThreadSafeQueue<AudioFrame> frameQueue;
    ::ThreadSafeQueue<SpeechEvent> eventQueue;
    for (const auto& frame : frames) frameQueue.Push(frame);

    VADWorker worker;
    worker.SetConfig(config);
    worker.SetFrameQueue(&frameQueue);
    worker.SetSpeechEventQueue(&eventQueue);
    worker.Start();

    RunResult result;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline) {
        SpeechEvent event;
        if (!eventQueue.WaitPop(event, 50ms)) continue;
        result.events.push_back(event);
        if (event.type == SpeechEventType::End ||
            event.type == SpeechEventType::Cancel) {
            result.terminal = true;
            break;
        }
    }
    worker.Stop();
    return result;
}

const SpeechEvent* FindFirst(const RunResult& result, SpeechEventType type) {
    for (const auto& event : result.events) {
        if (event.type == type) return &event;
    }
    return nullptr;
}

size_t CountType(const RunResult& result, SpeechEventType type) {
    return static_cast<size_t>(
        std::count_if(result.events.begin(), result.events.end(),
                      [type](const SpeechEvent& event) {
                          return event.type == type;
                      }));
}

bool TestShortSpeechCancelsWithDefaultConfig() {
    VADWorker::Config config;  // 默认：preRollMs=300, minSpeechMs=300
    // 10 帧静音填满 pre-roll，2 帧语音 + 22 帧静音（默认 endSilenceMs=700）。
    std::vector<AudioFrame> frames;
    std::vector<float> probs;
    int64_t ts = 0;
    for (int i = 0; i < 10; ++i) {
        frames.push_back(MakeFrame(ts));
        probs.push_back(0.0f);
        ts += fcitx::kFrameMs;
    }
    for (int i = 0; i < 2; ++i) {
        frames.push_back(MakeFrame(ts));
        probs.push_back(0.9f);
        ts += fcitx::kFrameMs;
    }
    for (int i = 0; i < 22; ++i) {
        frames.push_back(MakeFrame(ts));
        probs.push_back(0.0f);
        ts += fcitx::kFrameMs;
    }

    RunResult result = RunScenario(config, frames, probs);
    if (!Check(result.terminal, "short speech must reach a terminal event")) {
        return false;
    }
    if (!Check(CountType(result, SpeechEventType::Cancel) == 1,
               "short noise must be cancelled under default config") ||
        !Check(CountType(result, SpeechEventType::End) == 0,
               "short noise must not produce End")) {
        return false;
    }
    const SpeechEvent* begin = FindFirst(result, SpeechEventType::Begin);
    if (!Check(begin != nullptr, "Begin must be emitted")) return false;
    // onset 帧为 ts=352ms，pre-roll 满 300ms -> Begin 应为 52ms。
    if (!Check(begin->timestamp_ms == 52,
               "Begin timestamp must subtract full pre-roll")) {
        std::cerr << "begin timestamp=" << begin->timestamp_ms << '\n';
        return false;
    }
    return true;
}

bool TestPreRollNotFullBeginTimestamp() {
    VADWorker::Config config;
    // 直接从头开始说话：仅一帧 pre-roll（32ms）。
    std::vector<AudioFrame> frames;
    std::vector<float> probs;
    frames.push_back(MakeFrame(1000));
    probs.push_back(0.9f);
    frames.push_back(MakeFrame(1032));
    probs.push_back(0.9f);
    for (int i = 0; i < 22; ++i) {
        frames.push_back(MakeFrame(1064 + i * fcitx::kFrameMs));
        probs.push_back(0.0f);
    }

    RunResult result = RunScenario(config, frames, probs);
    if (!Check(result.terminal, "scenario must terminate")) return false;
    const SpeechEvent* begin = FindFirst(result, SpeechEventType::Begin);
    if (!Check(begin != nullptr, "Begin must be emitted")) return false;
    if (!Check(begin->timestamp_ms == 1000,
               "Begin timestamp must reflect actual available pre-roll")) {
        std::cerr << "begin timestamp=" << begin->timestamp_ms << '\n';
        return false;
    }
    const SpeechEvent* audio = FindFirst(result, SpeechEventType::Audio);
    if (!Check(audio != nullptr && audio->timestamp_ms == 1000 &&
                   audio->pcm.size() == kWindowSize,
               "pre-roll audio must be one frame starting at the first frame")) {
        return false;
    }
    return true;
}

bool TestMaxSpeechMsTruncatesContinuousSpeech() {
    VADWorker::Config config;
    config.preRollMs = 0;
    config.minSpeechMs = 0;
    config.maxSpeechMs = 200;
    config.startFrames = 2;

    std::vector<AudioFrame> frames;
    std::vector<float> probs;
    // 所有帧 timestamp 相同（模拟采集积压），时长必须仍按样本数计算。
    for (int i = 0; i < 20; ++i) {
        frames.push_back(MakeFrame(5000));
        probs.push_back(0.9f);
    }

    RunResult result = RunScenario(config, frames, probs);
    if (!Check(result.terminal, "continuous speech must be truncated")) {
        return false;
    }
    const SpeechEvent* end = FindFirst(result, SpeechEventType::End);
    if (!Check(end != nullptr, "too long speech must emit End")) return false;
    // onset 在第二帧（startFrames=2），到第 7 帧累计 7*32=224ms >= 200ms。
    if (!Check(end->timestamp_ms == 5000, "End timestamp must be current frame")) {
        return false;
    }
    const size_t audioEvents = CountType(result, SpeechEventType::Audio);
    if (!Check(audioEvents == 7,
               "MaxSpeechMs=200 must cut at 7 frames of 32ms (not pre-roll)")) {
        std::cerr << "audioEvents=" << audioEvents << '\n';
        return false;
    }
    return true;
}

bool TestMaxSpeechMsIncludesTrailingSilence() {
    VADWorker::Config config;
    config.preRollMs = 0;
    config.minSpeechMs = 64;
    config.maxSpeechMs = 300;
    config.endSilenceMs = 700;  // 22 帧静音 > 截断所需帧数
    config.startFrames = 2;

    std::vector<AudioFrame> frames;
    std::vector<float> probs;
    int64_t ts = 0;
    for (int i = 0; i < 3; ++i) {
        frames.push_back(MakeFrame(ts));
        probs.push_back(0.9f);
        ts += fcitx::kFrameMs;
    }
    for (int i = 0; i < 12; ++i) {
        frames.push_back(MakeFrame(ts));
        probs.push_back(0.0f);
        ts += fcitx::kFrameMs;
    }

    RunResult result = RunScenario(config, frames, probs);
    if (!Check(result.terminal, "speech + long silence must terminate")) {
        return false;
    }
    const SpeechEvent* end = FindFirst(result, SpeechEventType::End);
    if (!Check(end != nullptr, "trailing silence must trigger MaxSpeechMs End")) {
        return false;
    }
    const size_t audioEvents = CountType(result, SpeechEventType::Audio);
    // 3 帧语音（首帧为被清零的 pre-roll）+ 尾静音，总时长达到 300ms -> 10 帧时截断。
    if (!Check(audioEvents == 10,
               "MaxSpeechMs must count trailing silence as utterance audio")) {
        std::cerr << "audioEvents=" << audioEvents << '\n';
        return false;
    }
    return true;
}

bool TestInvalidConfigIsClamped() {
    VADWorker::Config config;
    config.preRollMs = -100;
    config.minSpeechMs = -50;
    config.maxSpeechMs = 0;
    config.endSilenceMs = -10;
    config.startFrames = 2;

    std::vector<AudioFrame> frames;
    std::vector<float> probs;
    int64_t ts = 0;
    for (int i = 0; i < 2; ++i) {
        frames.push_back(MakeFrame(ts));
        probs.push_back(0.9f);
        ts += fcitx::kFrameMs;
    }
    frames.push_back(MakeFrame(ts));
    probs.push_back(0.0f);

    RunResult result = RunScenario(config, frames, probs);
    if (!Check(result.terminal, "invalid config must still terminate")) {
        return false;
    }
    const SpeechEvent* begin = FindFirst(result, SpeechEventType::Begin);
    if (!Check(begin != nullptr, "Begin must be emitted")) return false;
    if (!Check(begin->timestamp_ms == fcitx::kFrameMs,
               "negative preRollMs must be treated as 0")) {
        return false;
    }
    // maxSpeechMs=0 clamp 为 1ms：onset 帧（32ms）即满足截断；
    // minSpeechMs clamp 为 0，因此应产生 End 而非 Cancel。
    if (!Check(FindFirst(result, SpeechEventType::End) != nullptr,
               "clamped minSpeechMs=0 must allow End")) {
        return false;
    }
    return true;
}

} // namespace

int main() {
    bool ok = true;
    ok = TestShortSpeechCancelsWithDefaultConfig() && ok;
    ok = TestPreRollNotFullBeginTimestamp() && ok;
    ok = TestMaxSpeechMsTruncatesContinuousSpeech() && ok;
    ok = TestMaxSpeechMsIncludesTrailingSilence() && ok;
    ok = TestInvalidConfigIsClamped() && ok;
    return ok ? 0 : 1;
}
