// PulseAudio 录音源路由（issue #54）与异步有界停止（issue #95）回归测试。
//
// 测试边界：真实 `PulseAudioCapture::Start/Stop` + 测试专用假 `libpulse.so.0`。
// 测试二进制的父进程为每个场景 fork 出一个子进程，子进程带上指向构建目录假库的
// `LD_LIBRARY_PATH` 与指向假 `pactl` 的 `PATH`，从而在**真实 dlopen 路径**上运行
// capture，不新增生产依赖注入层。
//
// 覆盖场景：
//   - success：dev==nullptr、不设 PA_STREAM_DONT_MOVE、无 pactl 子进程、身份/格式、正常出帧与释放
//   - fail-new：建流失败时 Start 返回 false、无资源泄漏、失败后可重试成功
//   - pause / rapid：保流丢弃不缓冲、跨快速暂停/恢复不泄漏旧帧且不重开流
//   - stalled-device-stop（#95）：设备挂起（5000ms 无帧）时 Stop() 在 <200ms 预算内返回，无 UAF，可重试
//   - stalled-connect-timeout（#95）：context/stream 建连挂死时 Start() 在超时预算内返回 false 并释放资源，恢复后可重试
//   - stream-failed-recovery：运行期流失败后 IsRunning() 立即变 false，可清理并重新 Start()
//   - partial-chunks-and-holes：非对齐分片（300 字节）与静音 hole（data=NULL）正确拼帧
//
// 所有场景均校验 libpulse 线程/锁协议哨兵 `fakepulse_protocol_violations() == 0`。

#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

#include "capture/pulse_audio_capture.h"
#include "support/fake_pulse.h"
#include "types.h"
#include "utils/thread_safe_queue.h"

namespace {

using namespace std::chrono_literals;
using SteadyClock = std::chrono::steady_clock;

// issue #95：设备挂起 / 服务静默时 Stop() 的最坏耗时预算上界。
constexpr auto kStopBudget = 200ms;

int g_failures = 0;

void Check(bool ok, const std::string& message) {
    if (!ok) {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

// 通过 dlopen/dlsym 获得的假库控制接口。测试可执行文件不链接假库。
struct FakePulse {
    void* handle = nullptr;
    decltype(&fakepulse_reset) reset = nullptr;
    decltype(&fakepulse_new_count) newCount = nullptr;
    decltype(&fakepulse_free_count) freeCount = nullptr;
    decltype(&fakepulse_context_new_count) contextNewCount = nullptr;
    decltype(&fakepulse_context_free_count) contextFreeCount = nullptr;
    decltype(&fakepulse_mainloop_new_count) mainloopNewCount = nullptr;
    decltype(&fakepulse_mainloop_free_count) mainloopFreeCount = nullptr;
    decltype(&fakepulse_read_count) readCount = nullptr;
    decltype(&fakepulse_protocol_violations) protocolViolations = nullptr;
    decltype(&fakepulse_dev_is_null) devIsNull = nullptr;
    decltype(&fakepulse_app_name) appName = nullptr;
    decltype(&fakepulse_stream_name) streamName = nullptr;
    decltype(&fakepulse_stream_direction) streamDirection = nullptr;
    decltype(&fakepulse_stream_flags) streamFlags = nullptr;
    decltype(&fakepulse_have_sample_spec) haveSampleSpec = nullptr;
    decltype(&fakepulse_sample_format) sampleFormat = nullptr;
    decltype(&fakepulse_sample_rate) sampleRate = nullptr;
    decltype(&fakepulse_channels) channels = nullptr;
    decltype(&fakepulse_set_fail_new) setFailNew = nullptr;
    decltype(&fakepulse_set_fail_read) setFailRead = nullptr;
    decltype(&fakepulse_set_stall_connect) setStallConnect = nullptr;
    decltype(&fakepulse_set_stall_stream) setStallStream = nullptr;
    decltype(&fakepulse_set_read_sample_value) setReadSampleValue = nullptr;
    decltype(&fakepulse_set_read_delay_ms) setReadDelayMs = nullptr;
    decltype(&fakepulse_set_chunk_bytes) setChunkBytes = nullptr;
    decltype(&fakepulse_set_emit_hole) setEmitHole = nullptr;
};

bool LoadFakePulse(FakePulse& fp) {
    fp.handle = dlopen("libpulse.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (!fp.handle) {
        std::cerr << "FAIL: dlopen fake libpulse.so.0: " << dlerror() << '\n';
        return false;
    }

#define LOAD(field, symbol)                                                        \
    do {                                                                           \
        fp.field = reinterpret_cast<decltype(fp.field)>(dlsym(fp.handle, symbol)); \
        if (!fp.field) {                                                           \
            std::cerr << "FAIL: dlsym " symbol ": " << dlerror() << '\n';          \
            return false;                                                          \
        }                                                                          \
    } while (false)

    LOAD(reset, "fakepulse_reset");
    LOAD(newCount, "fakepulse_new_count");
    LOAD(freeCount, "fakepulse_free_count");
    LOAD(contextNewCount, "fakepulse_context_new_count");
    LOAD(contextFreeCount, "fakepulse_context_free_count");
    LOAD(mainloopNewCount, "fakepulse_mainloop_new_count");
    LOAD(mainloopFreeCount, "fakepulse_mainloop_free_count");
    LOAD(readCount, "fakepulse_read_count");
    LOAD(protocolViolations, "fakepulse_protocol_violations");
    LOAD(devIsNull, "fakepulse_dev_is_null");
    LOAD(appName, "fakepulse_app_name");
    LOAD(streamName, "fakepulse_stream_name");
    LOAD(streamDirection, "fakepulse_stream_direction");
    LOAD(streamFlags, "fakepulse_stream_flags");
    LOAD(haveSampleSpec, "fakepulse_have_sample_spec");
    LOAD(sampleFormat, "fakepulse_sample_format");
    LOAD(sampleRate, "fakepulse_sample_rate");
    LOAD(channels, "fakepulse_channels");
    LOAD(setFailNew, "fakepulse_set_fail_new");
    LOAD(setFailRead, "fakepulse_set_fail_read");
    LOAD(setStallConnect, "fakepulse_set_stall_connect");
    LOAD(setStallStream, "fakepulse_set_stall_stream");
    LOAD(setReadSampleValue, "fakepulse_set_read_sample_value");
    LOAD(setReadDelayMs, "fakepulse_set_read_delay_ms");
    LOAD(setChunkBytes, "fakepulse_set_chunk_bytes");
    LOAD(setEmitHole, "fakepulse_set_emit_hole");
#undef LOAD
    return true;
}

bool PopFrameWithin(ThreadSafeQueue<fcitx::AudioFrame>& queue,
                    fcitx::AudioFrame& frame,
                    std::chrono::milliseconds timeout = 2000ms) {
    const auto deadline = SteadyClock::now() + timeout;
    while (SteadyClock::now() < deadline) {
        if (queue.TryPop(frame)) return true;
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

void CheckAllReleasedAndClean(const FakePulse& fp, const char* context) {
    Check(fp.protocolViolations() == 0,
          std::string(context) + ": zero libpulse thread/lock protocol violations");
    Check(fp.contextNewCount() == fp.contextFreeCount(),
          std::string(context) + ": all pa_context instances freed");
    Check(fp.mainloopNewCount() == fp.mainloopFreeCount(),
          std::string(context) + ": all pa_threaded_mainloop instances freed");
}

int RunChild(const std::string& scenario) {
    FakePulse fp;
    if (!LoadFakePulse(fp)) return 2;

    fp.reset();
    fp.setReadDelayMs(2);
    fp.setReadSampleValue(0x1234);

    ThreadSafeQueue<fcitx::AudioFrame> queue;
    fcitx::PulseAudioCapture capture;
    capture.SetFrameQueue(&queue);

    if (scenario == "fail-new") {
        fp.setFailNew(1);
        Check(!capture.Start(), "Start() returns false when pa_stream_new fails");
        Check(fp.newCount() == 1, "pa_stream_new attempted exactly once");
        Check(fp.freeCount() == 0, "no pa_stream_unref for a stream that was never created");
        Check(!capture.IsRunning(), "capture not running after failed Start");
        CheckAllReleasedAndClean(fp, "fail-new");

        // 失败后恢复可重试
        fp.setFailNew(0);
        Check(capture.Start(), "Start() succeeds on retry after earlier failure");
        fcitx::AudioFrame frame;
        Check(PopFrameWithin(queue, frame), "frames arrive after retry");
        capture.Stop();
        Check(fp.freeCount() == 1, "retried stream freed once");
        CheckAllReleasedAndClean(fp, "fail-new-retry");
        return g_failures == 0 ? 0 : 1;
    }

    if (scenario == "stalled-connect-timeout") {
        // 1) context 建连挂死：Start() 必须在超时预算内有界返回 false
        fp.setStallConnect(1);
        auto t0 = SteadyClock::now();
        Check(!capture.Start(), "Start() fails boundedly when context never becomes ready");
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            SteadyClock::now() - t0);
        Check(elapsed >= fcitx::PulseAudioCapture::kConnectTimeout - 100ms &&
                  elapsed <= fcitx::PulseAudioCapture::kConnectTimeout + 1000ms,
              "context stall Start() returned within connect timeout budget (" +
                  std::to_string(elapsed.count()) + "ms)");
        Check(!capture.IsRunning(), "capture not running after context connect timeout");
        CheckAllReleasedAndClean(fp, "stalled-context");

        // 2) stream 建连挂死：Start() 同样在超时预算内返回 false 并释放 stream/context/mainloop
        fp.setStallConnect(0);
        fp.setStallStream(1);
        t0 = SteadyClock::now();
        Check(!capture.Start(), "Start() fails boundedly when stream never becomes ready");
        elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            SteadyClock::now() - t0);
        Check(elapsed >= fcitx::PulseAudioCapture::kConnectTimeout - 100ms &&
                  elapsed <= fcitx::PulseAudioCapture::kConnectTimeout + 1000ms,
              "stream stall Start() returned within connect timeout budget (" +
                  std::to_string(elapsed.count()) + "ms)");
        Check(fp.newCount() == 1 && fp.freeCount() == 1,
              "stalled stream was unref'd cleanly on timeout");
        CheckAllReleasedAndClean(fp, "stalled-stream");

        // 3) 服务恢复后再次 Start() 正常工作
        fp.setStallStream(0);
        Check(capture.Start(), "Start() recovers after connect/stream stall");
        fcitx::AudioFrame frame;
        Check(PopFrameWithin(queue, frame), "frames arrive after stall recovery");
        capture.Stop();
        Check(fp.newCount() == 2 && fp.freeCount() == 2, "recovered stream freed cleanly");
        CheckAllReleasedAndClean(fp, "stalled-connect-recovery");
        return g_failures == 0 ? 0 : 1;
    }

    if (scenario == "stalled-device-stop") {
        // 模拟设备挂起：首帧送达后设备 5000ms 不再产出任何音频。
        // 旧同步 pa_simple_read 实现下 Stop() 会卡满 5000ms；
        // 异步 pa_threaded_mainloop 必须在 kStopBudget (200ms) 内立刻完成停止。
        fp.setReadDelayMs(5000);
        Check(capture.Start(), "Start() succeeds before device stalls");
        fcitx::AudioFrame frame;
        Check(PopFrameWithin(queue, frame), "initial frame arrives before device stalls");

        const auto stopBegin = SteadyClock::now();
        capture.Stop();
        const auto stopElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            SteadyClock::now() - stopBegin);
        Check(stopElapsed < kStopBudget,
              "Stop() returned within 200ms budget while device stalled (" +
                  std::to_string(stopElapsed.count()) + "ms)");
        Check(!capture.IsRunning(), "IsRunning() false after stalled Stop");
        Check(fp.newCount() == 1 && fp.freeCount() == 1,
              "stalled stream freed cleanly without UAF");
        CheckAllReleasedAndClean(fp, "stalled-device-stop");

        // 停止后可再次 Start() 恢复
        fp.setReadDelayMs(2);
        fp.setReadSampleValue(0x3456);
        queue.Clear();
        Check(capture.Start(), "Start() succeeds after stalled Stop()");
        Check(PopFrameWithin(queue, frame), "frames arrive after restarting");
        Check(frame.pcm[0] == 0x3456, "restarted capture delivers fresh samples");
        capture.Stop();
        Check(fp.newCount() == 2 && fp.freeCount() == 2, "restarted stream freed cleanly");
        CheckAllReleasedAndClean(fp, "stalled-device-restart");
        return g_failures == 0 ? 0 : 1;
    }

    if (scenario == "stream-failed-recovery") {
        Check(capture.Start(), "Start() succeeds");
        fcitx::AudioFrame frame;
        Check(PopFrameWithin(queue, frame), "initial frame arrives");

        fp.setFailRead(1);
        const auto failDeadline = SteadyClock::now() + 2s;
        while (capture.IsRunning() && SteadyClock::now() < failDeadline) {
            std::this_thread::sleep_for(2ms);
        }
        Check(!capture.IsRunning(), "IsRunning() reflects stream failure");

        capture.Stop();
        Check(fp.freeCount() == 1, "failed stream freed on Stop()");
        CheckAllReleasedAndClean(fp, "stream-failed");

        fp.setFailRead(0);
        fp.setReadSampleValue(0x4321);
        queue.Clear();
        Check(capture.Start(), "Start() recovers after stream failure");
        Check(PopFrameWithin(queue, frame), "frames arrive after recovery");
        Check(frame.pcm[0] == 0x4321, "recovered stream delivers fresh samples");
        capture.Stop();
        Check(fp.newCount() == 2 && fp.freeCount() == 2, "recovered stream freed cleanly");
        CheckAllReleasedAndClean(fp, "stream-failed-recovery");
        return g_failures == 0 ? 0 : 1;
    }

    if (scenario == "partial-chunks-and-holes") {
        // 300 字节非 1024 对齐分片 + 先注入一个 300 字节静音 hole，随后持续 0x0123 采样。
        fp.setChunkBytes(300);
        fp.setEmitHole(1);
        fp.setReadSampleValue(0x0123);
        Check(capture.Start(), "Start() succeeds with unaligned chunks and hole");

        fcitx::AudioFrame frame;
        Check(PopFrameWithin(queue, frame), "assembled full 512-sample frame from 300-byte chunks");
        // 前 150 个样本（300 字节）来自 hole，应为 0；后半段来自 0x0123。
        Check(frame.pcm[0] == 0 && frame.pcm[149] == 0, "hole bytes zero-filled");
        Check(frame.pcm[150] == 0x0123 && frame.pcm[fcitx::kWindowSize - 1] == 0x0123,
              "subsequent unaligned chunks assembled into the same frame");

        capture.Stop();
        Check(fp.newCount() == 1 && fp.freeCount() == 1, "stream freed once");
        CheckAllReleasedAndClean(fp, "partial-chunks-and-holes");
        return g_failures == 0 ? 0 : 1;
    }

    if (scenario != "success" && scenario != "pause" && scenario != "rapid") {
        std::cerr << "FAIL: unknown scenario '" << scenario << "'\n";
        return 2;
    }

    Check(capture.Start(), "Start() succeeds");
    Check(capture.IsRunning(), "IsRunning() true after Start");
    Check(fp.newCount() == 1, "pa_stream_new called once");
    Check(fp.devIsNull() == 1,
          "dev == nullptr (routing delegated to the audio service)");
    Check((fp.streamFlags() & PA_STREAM_DONT_MOVE) == 0,
          "PA_STREAM_DONT_MOVE must not be set (audio manager can move the stream)");
    Check(std::strcmp(fp.appName(), "fcitx5-voice-input") == 0,
          "application name unchanged");
    Check(std::strcmp(fp.streamName(), "voice input") == 0, "stream name unchanged");
    Check(fp.streamDirection() == PA_STREAM_RECORD, "record stream direction");
    Check(fp.haveSampleSpec() == 1, "sample spec provided");
    Check(fp.sampleFormat() == PA_SAMPLE_S16LE, "S16LE sample format");
    Check(fp.sampleRate() == 16000, "16kHz sample rate");
    Check(fp.channels() == 1, "mono channels");

    fcitx::AudioFrame frame;
    const bool gotFrame = PopFrameWithin(queue, frame);
    Check(gotFrame, "capture pushes frames onto the queue");
    if (gotFrame) {
        Check(frame.pcm[0] == 0x1234, "frame carries pa_stream_peek data");
        Check(frame.pcm[fcitx::kWindowSize - 1] == 0x1234, "full 512-sample window filled");
    }
    // DeliverFrame() executes before pa_stream_drop() releases the peeked buffer,
    // so wait boundedly for the drop counter to reflect completion.
    const auto dropDeadline = SteadyClock::now() + 2s;
    while (fp.readCount() == 0 && SteadyClock::now() < dropDeadline) {
        std::this_thread::sleep_for(1ms);
    }
    Check(fp.readCount() >= 1, "pa_stream_peek/drop was called");

    if (scenario == "pause" || scenario == "rapid") {
        if (scenario == "rapid") {
            // 非对齐分片保证暂停瞬间队列内留有半帧，验证恢复后清掉旧半帧不混拼。
            fp.setChunkBytes(300);
            fp.setReadDelayMs(5);
            const auto reads = fp.readCount();
            const auto readDeadline = SteadyClock::now() + 2s;
            while (fp.readCount() == reads && SteadyClock::now() < readDeadline) {
                std::this_thread::sleep_for(1ms);
            }
            Check(fp.readCount() > reads, "unaligned chunks active before rapid pause/resume");
        }
        capture.SetDeliveryEnabled(false);
        queue.Clear();
        const auto pausedReads = fp.readCount();
        const auto pauseDeadline = SteadyClock::now() + 2s;
        while (scenario == "pause" && fp.readCount() < pausedReads + 3 &&
               SteadyClock::now() < pauseDeadline) {
            std::this_thread::sleep_for(1ms);
        }
        if (scenario == "pause") {
            Check(fp.readCount() >= pausedReads + 3, "paused capture keeps consuming stream");
        }
        Check(queue.Empty(), "paused capture discards audio rather than buffering it");
        Check(fp.newCount() == 1 && fp.freeCount() == 0, "pause retains the same stream");
        fp.setReadSampleValue(0x2345);
        capture.SetDeliveryEnabled(true);
        const bool resumed = PopFrameWithin(queue, frame);
        Check(resumed, "delivery resumes without reopening capture");
        if (resumed) {
            Check(frame.pcm[0] == 0x2345 && frame.pcm[fcitx::kWindowSize - 1] == 0x2345,
                  "resume contains only fresh audio (no stale half-frame residue)");
        }
        Check(fp.newCount() == 1, "resume reuses the audio manager's stream");
    }

    capture.Stop();
    Check(!capture.IsRunning(), "IsRunning() false after Stop");
    Check(fp.freeCount() == 1, "pa_stream_unref called once on Stop");
    CheckAllReleasedAndClean(fp, scenario.c_str());

    return g_failures == 0 ? 0 : 1;
}

std::string SelfExe() {
    char buffer[4096];
    const ssize_t length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0) return {};
    buffer[length] = '\0';
    return buffer;
}

std::string EnvOrEmpty(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

// 父进程：为每个场景 fork/exec 自身作为子进程，注入假库与假 pactl 的搜索路径。
int RunParent(const std::string& fakeLibDir, const std::string& fakePactlDir) {
    const std::string exe = SelfExe();
    Check(!exe.empty(), "resolve /proc/self/exe");

    const std::string fakeLib = fakeLibDir + "/libpulse.so.0";
    Check(access(fakeLib.c_str(), R_OK) == 0, "fake libpulse.so.0 exists: " + fakeLib);
    const std::string fakePactl = fakePactlDir + "/pactl";
    Check(access(fakePactl.c_str(), X_OK) == 0, "fake pactl exists: " + fakePactl);

    const std::string marker = fakePactlDir + "/pactl-called.marker";
    const std::string childLd =
        fakeLibDir + (EnvOrEmpty("LD_LIBRARY_PATH").empty()
                          ? ""
                          : ":" + EnvOrEmpty("LD_LIBRARY_PATH"));
    const std::string childPath =
        fakePactlDir +
        (EnvOrEmpty("PATH").empty() ? "" : ":" + EnvOrEmpty("PATH"));

    const char* scenarios[] = {
        "success",
        "fail-new",
        "pause",
        "rapid",
        "stalled-device-stop",
        "stalled-connect-timeout",
        "stream-failed-recovery",
        "partial-chunks-and-holes",
    };

    for (const char* scenario : scenarios) {
        std::remove(marker.c_str());

        const pid_t pid = fork();
        if (pid == 0) {
            setenv("LD_LIBRARY_PATH", childLd.c_str(), 1);
            setenv("PATH", childPath.c_str(), 1);
            setenv("PULSE_FAKE_PACTL_MARKER", marker.c_str(), 1);
            execl(exe.c_str(), exe.c_str(), "child", scenario, static_cast<char*>(nullptr));
            std::perror("execl");
            _exit(127);
        }
        if (pid < 0) {
            Check(false, "fork failed");
            continue;
        }

        int status = 0;
        waitpid(pid, &status, 0);
        Check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
              std::string("scenario '") + scenario + "' passed in subprocess");
        Check(access(marker.c_str(), F_OK) != 0,
              std::string("no pactl subprocess invoked (scenario '") + scenario + "')");
    }

    if (g_failures == 0) {
        std::cout << "pulse capture routing & async stop: all scenarios passed\n";
    }
    return g_failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "child") == 0) {
        return RunChild(argv[2]);
    }
    if (argc < 3) {
        std::cerr << "usage: " << argv[0] << " <fake-lib-dir> <fake-pactl-dir>\n";
        return 2;
    }
    return RunParent(argv[1], argv[2]);
}
