// 假 libpipewire-0.3 实现，仅在测试中通过 LD_LIBRARY_PATH 加载。
// 见 tests/support/fake_pipewire.h 的接口说明。
//
// 编译期直接包含上游 <pipewire/pipewire.h>，因此导出的 21 个 pw_* 入口与 SDK
// 声明逐字一致（含 pw_properties_new / pw_init 的可变参数与 SPA_SENTINEL），
// 无需手写、猜测函数指针签名。

#include "fake_pipewire.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

#include <pipewire/pipewire.h>

namespace {

constexpr unsigned kDefaultSamplesPerBuffer = 512;
constexpr unsigned kDefaultCallbackIntervalMs = 2;
constexpr auto kHoldTimeout = std::chrono::seconds(2);

// 单一全局状态：测试进程内只会有一个 capture / 一条 stream 处于活动状态。
struct State {
    std::mutex mutex;
    std::condition_variable cv;

    unsigned streamNew = 0;
    unsigned streamDestroy = 0;
    unsigned streamConnect = 0;
    unsigned streamDisconnect = 0;
    unsigned streamQueue = 0;
    unsigned coreDisconnect = 0;
    unsigned contextDestroy = 0;
    unsigned loopStart = 0;
    unsigned loopStop = 0;
    unsigned loopDestroy = 0;
    unsigned dequeue = 0;
    unsigned destroyWhileCallbackActive = 0;
    unsigned destroyWhileConnected = 0;
    unsigned emptyMode = 0;
    bool oneValidBuffer = false;

    float sampleValue = 0.0f;
    unsigned samplesPerBuffer = kDefaultSamplesPerBuffer;
    unsigned callbackIntervalMs = kDefaultCallbackIntervalMs;

    bool holdArmed = false;
    bool dequeueHeld = false;
    bool releaseHeld = false;
    float heldValue = 0.0f;

    bool haveStream = false;
    bool connected = false;
    pw_stream_events events{};
    void* userdata = nullptr;
    void* stream = nullptr;

    // Main loop and data-loop (RT) are separate threads, matching real PipeWire:
    // pw_thread_loop_stop() only joins the main loop thread; the RT callback
    // thread keeps running until the context is destroyed.
    bool running = false;
    std::thread mainThread;
    bool rtRunning = false;
    std::thread rtThread;
    bool callbackActive = false;

    std::string log;
};

State& G() {
    static State state;
    return state;
}

// 不透明句柄：真实 SDK 只做前向声明，这里给出最小定义以便分配/释放。
struct FakeLoop {
    int magic = 0x10;
};
struct FakeContext {
    int magic = 0x20;
};
struct FakeCore {
    int magic = 0x30;
};

// 一个可复用的 capture buffer：vector 持有 float 数据，spa_buffer/spa_data/
// spa_chunk/pw_buffer 与之绑定（vector 在设置指针前一次性 assign，不再扩容）。
struct FakeStream {
    std::vector<float> samples;
    spa_chunk chunk{};
    spa_data data{};
    spa_buffer buffer{};
    pw_buffer pwbuf{};
};

void InitBuffer(FakeStream* stream, unsigned sampleCount) {
    const unsigned count = sampleCount ? sampleCount : kDefaultSamplesPerBuffer;
    stream->samples.assign(count, 0.0f);

    const uint32_t bytes = static_cast<uint32_t>(count * sizeof(float));
    stream->chunk.offset = 0;
    stream->chunk.size = bytes;
    stream->chunk.stride = static_cast<int32_t>(sizeof(float));
    stream->chunk.flags = 0;

    stream->data.type = SPA_DATA_MemPtr;
    stream->data.flags = SPA_DATA_FLAG_READABLE;
    stream->data.fd = -1;
    stream->data.mapoffset = 0;
    stream->data.maxsize = bytes;
    stream->data.data = stream->samples.data();
    stream->data.chunk = &stream->chunk;

    stream->buffer.n_metas = 0;
    stream->buffer.metas = nullptr;
    stream->buffer.n_datas = 1;
    stream->buffer.datas = &stream->data;

    stream->pwbuf.buffer = &stream->buffer;
    stream->pwbuf.user_data = nullptr;
    stream->pwbuf.size = 0;
    stream->pwbuf.requested = 0;
}

template <typename Fn>
auto Read(Fn&& fn) {
    State& g = G();
    std::lock_guard<std::mutex> lock(g.mutex);
    return fn(g);
}

} // namespace

extern "C" {

// ── pw_* SDK 精确签名 ──────────────────────────────────────────────────

void pw_init(int* argc, char*** argv) {
    (void)argc;
    (void)argv;
}

void pw_deinit(void) {}

struct pw_thread_loop* pw_thread_loop_new(const char* name, const struct spa_dict* props) {
    (void)name;
    (void)props;
    return reinterpret_cast<pw_thread_loop*>(new FakeLoop{});
}

struct pw_loop* pw_thread_loop_get_loop(struct pw_thread_loop* loop) {
    return reinterpret_cast<pw_loop*>(loop);
}

struct pw_context* pw_context_new(struct pw_loop* main_loop, struct pw_properties* props,
                                  size_t user_data_size) {
    (void)main_loop;
    (void)user_data_size;
    if (props) std::free(props);

    State& g = G();
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        g.rtRunning = false;
        g.releaseHeld = true;
        g.cv.notify_all();
    }
    if (g.rtThread.joinable()) g.rtThread.join();
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        g.rtRunning = true;
        g.releaseHeld = false;
        g.callbackActive = false;
    }
    g.rtThread = std::thread([] {
        State& state = G();
        for (;;) {
            pw_stream_events events{};
            void* userdata = nullptr;
            bool deliver = false;
            unsigned interval = kDefaultCallbackIntervalMs;
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                if (!state.rtRunning) break;
                interval = state.callbackIntervalMs;
                if (state.connected && state.haveStream && state.events.process) {
                    events = state.events;
                    userdata = state.userdata;
                    deliver = true;
                    state.callbackActive = true;
                }
            }
            if (deliver) {
                events.process(userdata);
                std::lock_guard<std::mutex> lock(state.mutex);
                state.callbackActive = false;
                state.cv.notify_all();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(interval));
        }
    });
    return reinterpret_cast<pw_context*>(new FakeContext{});
}

struct pw_core* pw_context_connect(struct pw_context* context, struct pw_properties* props,
                                   size_t user_data_size) {
    (void)context;
    (void)user_data_size;
    if (props) std::free(props);
    return reinterpret_cast<pw_core*>(new FakeCore{});
}

void pw_context_destroy(struct pw_context* context) {
    State& g = G();
    std::thread rtThread;
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        ++g.contextDestroy;
        g.log += "context_destroy;";
        g.rtRunning = false;
        g.releaseHeld = true;
        g.cv.notify_all();
        rtThread = std::move(g.rtThread);
    }
    if (rtThread.joinable()) rtThread.join();
    delete reinterpret_cast<FakeContext*>(context);
}

struct pw_properties* pw_properties_new(const char* key, ...) {
    (void)key;
    // 所有权随即交给 pw_stream_new/pw_context_connect，用 free 释放即可。
    return static_cast<struct pw_properties*>(std::calloc(1, sizeof(struct pw_properties)));
}

struct pw_stream* pw_stream_new(struct pw_core* core, const char* name,
                                struct pw_properties* props) {
    (void)core;
    (void)name;
    if (props) std::free(props);

    State& g = G();
    std::lock_guard<std::mutex> lock(g.mutex);
    auto* stream = new FakeStream{};
    InitBuffer(stream, g.samplesPerBuffer);
    g.stream = stream;
    g.haveStream = false;
    g.connected = false;
    ++g.streamNew;
    return reinterpret_cast<pw_stream*>(stream);
}

void pw_stream_add_listener(struct pw_stream* stream, struct spa_hook* listener,
                            const struct pw_stream_events* events, void* data) {
    (void)listener;
    Read([&](State& g) {
        g.events = *events;
        g.userdata = data;
        g.haveStream = true;
        g.stream = reinterpret_cast<FakeStream*>(stream);
    });
}

int pw_stream_connect(struct pw_stream* stream, enum pw_direction direction,
                      uint32_t target_id, enum pw_stream_flags flags,
                      const struct spa_pod** params, uint32_t n_params) {
    (void)direction;
    (void)target_id;
    (void)flags;
    (void)params;
    (void)n_params;
    Read([&](State& g) {
        ++g.streamConnect;
        g.log += "stream_connect;";
        g.stream = reinterpret_cast<FakeStream*>(stream);
        g.connected = true;
    });
    return 0;
}

int pw_stream_disconnect(struct pw_stream* stream) {
    State& g = G();
    std::unique_lock<std::mutex> lock(g.mutex);
    ++g.streamDisconnect;
    g.log += "stream_disconnect;";
    if (g.stream == reinterpret_cast<FakeStream*>(stream)) {
        // Stop scheduling new callbacks and wait for any in-flight process
        // callback before returning (bounded by kHoldTimeout).
        g.connected = false;
        g.cv.notify_all();
        g.cv.wait_for(lock, kHoldTimeout, [&] { return !g.callbackActive; });
    }
    return 0;
}

struct pw_buffer* pw_stream_dequeue_buffer(struct pw_stream* stream) {
    auto* s = reinterpret_cast<FakeStream*>(stream);
    State& g = G();
    std::unique_lock<std::mutex> lock(g.mutex);
    ++g.dequeue;

    const auto emptyMode = g.oneValidBuffer ? 0 : g.emptyMode;
    g.oneValidBuffer = false;
    float value = g.sampleValue;
    if (g.holdArmed) {
        // 阻塞点：快照“旧”样本值并等待释放（或 2s 超时），模拟一个已取 epoch、
        // 仍在写的 RT 回调跨 pause/resume。
        g.holdArmed = false;
        g.heldValue = value;
        g.dequeueHeld = true;
        g.cv.notify_all();
        g.cv.wait_for(lock, kHoldTimeout, [&] { return g.releaseHeld; });
        g.dequeueHeld = false;
        g.releaseHeld = false;
        value = g.heldValue;
    }
    lock.unlock();

    for (float& sample : s->samples) sample = value;
    s->buffer.n_datas = emptyMode == 2 ? 0 : 1;
    s->data.chunk = emptyMode == 3 ? nullptr : &s->chunk;
    s->data.data = emptyMode == 4 ? nullptr : s->samples.data();
    if (emptyMode == 1) return nullptr;
    return &s->pwbuf;
}

int pw_stream_queue_buffer(struct pw_stream* stream, struct pw_buffer* buffer) {
    (void)stream;
    (void)buffer;
    Read([](State& g) { ++g.streamQueue; });
    return 0;
}

void pw_stream_destroy(struct pw_stream* stream) {
    State& g = G();
    {
        std::unique_lock<std::mutex> lock(g.mutex);
        ++g.streamDestroy;
        g.log += "stream_destroy;";
        if (g.stream == reinterpret_cast<FakeStream*>(stream)) {
            // Record lifecycle violations: destroying a still-connected stream,
            // or while its RT process callback is running.
            if (g.connected) ++g.destroyWhileConnected;
            const bool active = g.callbackActive;
            if (active) ++g.destroyWhileCallbackActive;
            g.stream = nullptr;
            g.haveStream = false;
            g.connected = false;
            g.events = pw_stream_events{};
            g.userdata = nullptr;
            if (active) {
                g.cv.wait_for(lock, kHoldTimeout, [&] { return !g.callbackActive; });
            }
        }
    }
    delete reinterpret_cast<FakeStream*>(stream);
}

int pw_core_disconnect(struct pw_core* core) {
    Read([](State& g) {
        ++g.coreDisconnect;
        g.log += "core_disconnect;";
    });
    delete reinterpret_cast<FakeCore*>(core);
    return 0;
}

void pw_thread_loop_destroy(struct pw_thread_loop* loop) {
    Read([](State& g) {
        ++g.loopDestroy;
        g.log += "loop_destroy;";
    });
    delete reinterpret_cast<FakeLoop*>(loop);
}

int pw_thread_loop_start(struct pw_thread_loop* loop) {
    (void)loop;
    State& g = G();
    std::lock_guard<std::mutex> lock(g.mutex);
    ++g.loopStart;
    g.log += "loop_start;";
    if (g.running) return 0;
    g.running = true;
    g.mainThread = std::thread([] {
        State& state = G();
        std::unique_lock<std::mutex> lock(state.mutex);
        state.cv.wait(lock, [&] { return !state.running; });
    });
    return 0;
}

void pw_thread_loop_stop(struct pw_thread_loop* loop) {
    (void)loop;
    State& g = G();
    std::thread thread;
    {
        std::lock_guard<std::mutex> lock(g.mutex);
        ++g.loopStop;
        g.log += "loop_stop;";
        if (!g.running) return;
        g.running = false;
        g.cv.notify_all();
        thread = std::move(g.mainThread);
    }
    if (thread.joinable()) thread.join();
}

void pw_thread_loop_lock(struct pw_thread_loop* loop) {
    (void)loop;
}

void pw_thread_loop_unlock(struct pw_thread_loop* loop) {
    (void)loop;
}

const char* pw_stream_state_as_string(enum pw_stream_state state) {
    switch (state) {
    case PW_STREAM_STATE_ERROR:
        return "error";
    case PW_STREAM_STATE_UNCONNECTED:
        return "unconnected";
    case PW_STREAM_STATE_CONNECTING:
        return "connecting";
    case PW_STREAM_STATE_PAUSED:
        return "paused";
    case PW_STREAM_STATE_STREAMING:
        return "streaming";
    }
    return "unknown";
}

// ── fakepw_* 控制接口 ─────────────────────────────────────────────────

void fakepw_reset(void) {
    Read([](State& g) {
        g.streamNew = 0;
        g.streamDestroy = 0;
        g.streamConnect = 0;
        g.streamDisconnect = 0;
        g.streamQueue = 0;
        g.coreDisconnect = 0;
        g.contextDestroy = 0;
        g.loopStart = 0;
        g.loopStop = 0;
        g.loopDestroy = 0;
        g.dequeue = 0;
        g.destroyWhileCallbackActive = 0;
        g.destroyWhileConnected = 0;
        g.emptyMode = 0;
        g.oneValidBuffer = false;
        g.sampleValue = 0.0f;
        g.samplesPerBuffer = kDefaultSamplesPerBuffer;
        g.callbackIntervalMs = kDefaultCallbackIntervalMs;
        g.holdArmed = false;
        g.dequeueHeld = false;
        g.releaseHeld = false;
        g.heldValue = 0.0f;
        g.haveStream = false;
        g.connected = false;
        g.stream = nullptr;
        g.events = pw_stream_events{};
        g.userdata = nullptr;
        g.log.clear();
    });
}

unsigned fakepw_stream_new_count(void) {
    return Read([](State& g) { return g.streamNew; });
}
unsigned fakepw_stream_destroy_count(void) {
    return Read([](State& g) { return g.streamDestroy; });
}
unsigned fakepw_stream_connect_count(void) {
    return Read([](State& g) { return g.streamConnect; });
}
unsigned fakepw_stream_disconnect_count(void) {
    return Read([](State& g) { return g.streamDisconnect; });
}
unsigned fakepw_destroy_while_callback_active_count(void) {
    return Read([](State& g) { return g.destroyWhileCallbackActive; });
}
unsigned fakepw_destroy_while_connected_count(void) {
    return Read([](State& g) { return g.destroyWhileConnected; });
}
unsigned fakepw_stream_queue_count(void) {
    return Read([](State& g) { return g.streamQueue; });
}
unsigned fakepw_core_disconnect_count(void) {
    return Read([](State& g) { return g.coreDisconnect; });
}
unsigned fakepw_context_destroy_count(void) {
    return Read([](State& g) { return g.contextDestroy; });
}
unsigned fakepw_thread_loop_start_count(void) {
    return Read([](State& g) { return g.loopStart; });
}
unsigned fakepw_thread_loop_stop_count(void) {
    return Read([](State& g) { return g.loopStop; });
}
unsigned fakepw_thread_loop_destroy_count(void) {
    return Read([](State& g) { return g.loopDestroy; });
}
unsigned fakepw_dequeue_count(void) {
    return Read([](State& g) { return g.dequeue; });
}

void fakepw_set_sample_value(float value) {
    Read([&](State& g) { g.sampleValue = value; });
}
void fakepw_set_samples_per_buffer(unsigned count) {
    Read([&](State& g) { g.samplesPerBuffer = count; });
}
void fakepw_set_callback_interval_ms(unsigned ms) {
    Read([&](State& g) { g.callbackIntervalMs = ms; });
}

void fakepw_set_empty_mode(unsigned mode) {
    Read([&](State& g) { g.emptyMode = mode; });
}

void fakepw_deliver_one_valid_buffer(void) {
    Read([](State& g) { g.oneValidBuffer = true; });
}

void fakepw_hold_next_dequeue(void) {
    Read([](State& g) { g.holdArmed = true; });
}
int fakepw_dequeue_held(void) {
    return Read([](State& g) { return g.dequeueHeld ? 1 : 0; });
}
void fakepw_release_held_dequeue(void) {
    State& g = G();
    std::lock_guard<std::mutex> lock(g.mutex);
    g.releaseHeld = true;
    g.cv.notify_all();
}
float fakepw_held_sample_value(void) {
    return Read([](State& g) { return g.heldValue; });
}

unsigned fakepw_operation_log(char* buffer, unsigned size) {
    if (!buffer || size == 0) return 0;
    State& g = G();
    std::lock_guard<std::mutex> lock(g.mutex);
    const unsigned length = static_cast<unsigned>(
        std::min<size_t>(g.log.size(), static_cast<size_t>(size) - 1));
    g.log.copy(buffer, length);
    buffer[length] = '\0';
    return length;
}

void fakepw_trigger_stream_error(const char* message) {
    pw_stream_events events{};
    void* userdata = nullptr;
    bool hasStream = false;
    Read([&](State& g) {
        if (g.haveStream) {
            events = g.events;
            userdata = g.userdata;
            hasStream = true;
        }
    });
    if (hasStream && events.state_changed) {
        events.state_changed(userdata, PW_STREAM_STATE_STREAMING, PW_STREAM_STATE_ERROR,
                            message);
    }
}

} // extern "C"
