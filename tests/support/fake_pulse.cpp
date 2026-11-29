// 假 libpulse 异步实现（pa_threaded_mainloop / pa_context / pa_stream），
// 仅在测试中通过 LD_LIBRARY_PATH 或测试目标加载。
// 见 tests/support/fake_pulse.h 的接口说明。

#include "fake_pulse.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <pulse/pulseaudio.h>

namespace {

using SteadyClock = std::chrono::steady_clock;

struct GlobalState {
    std::mutex mutex;

    unsigned streamNewCount = 0;
    unsigned streamFreeCount = 0;
    unsigned contextNewCount = 0;
    unsigned contextFreeCount = 0;
    unsigned mainloopNewCount = 0;
    unsigned mainloopFreeCount = 0;
    unsigned readCount = 0;
    unsigned protocolViolations = 0;

    bool devWasNull = true;
    std::string dev;
    std::string appName;
    std::string streamName;
    int direction = -1;
    int streamFlags = 0;
    bool haveSampleSpec = false;
    int sampleFormat = -1;
    uint32_t sampleRate = 0;
    uint8_t channels = 0;

    bool failNew = false;
    bool failRead = false;
    bool stallConnect = false;
    bool stallStream = false;
    int16_t readSampleValue = 0;
    unsigned readDelayMs = 2;
    unsigned chunkBytes = 1024;
    bool emitHoleOnce = false;
    unsigned stopDelayMs = 0;
};

GlobalState& G() {
    static GlobalState state;
    return state;
}

template <typename Fn>
auto WithGlobal(Fn&& fn) {
    GlobalState& g = G();
    std::lock_guard<std::mutex> lock(g.mutex);
    return fn(g);
}

void RecordViolation() {
    WithGlobal([](GlobalState& g) { ++g.protocolViolations; });
}

std::string& NameBuffer() {
    static thread_local std::string buffer;
    return buffer;
}

struct FakeChunk {
    bool isHole = false;
    size_t holeBytes = 0;
    std::vector<uint8_t> data;
};

} // namespace

struct pa_threaded_mainloop {
    std::mutex lock;
    std::condition_variable wakeCv;
    std::thread loopThread;
    std::thread::id loopThreadId{};
    std::thread::id lockOwner{};
    bool lockHeld = false;
    bool running = false;
    bool stopRequested = false;

    pa_mainloop_api api{};
    pa_context* activeContext = nullptr;

    void AssertLockedIfRunning() const {
        if (running && (!lockHeld || lockOwner != std::this_thread::get_id())) {
            RecordViolation();
        }
    }
};

struct pa_context {
    pa_threaded_mainloop* mainloop = nullptr;
    std::string appName;
    int refCount = 1;
    pa_context_state_t state = PA_CONTEXT_UNCONNECTED;
    int lastErrno = PA_OK;
    bool connectPending = false;
    pa_context_notify_cb_t stateCb = nullptr;
    void* stateUserdata = nullptr;
    pa_stream* activeStream = nullptr;
};

struct pa_stream {
    pa_context* context = nullptr;
    std::string name;
    int refCount = 1;
    pa_stream_state_t state = PA_STREAM_UNCONNECTED;
    bool connectPending = false;
    pa_stream_notify_cb_t stateCb = nullptr;
    void* stateUserdata = nullptr;
    pa_stream_request_cb_t readCb = nullptr;
    void* readUserdata = nullptr;

    std::deque<FakeChunk> chunks;
    bool hasPeeked = false;
    SteadyClock::time_point nextEmitAt{};
};

namespace {

void RunMainloop(pa_threaded_mainloop* m) {
    std::unique_lock<std::mutex> lk(m->lock);
    m->loopThreadId = std::this_thread::get_id();
    m->lockHeld = true;
    m->lockOwner = m->loopThreadId;

    while (!m->stopRequested) {
        auto nextWake = SteadyClock::now() + std::chrono::milliseconds(50);

        pa_context* ctx = m->activeContext;
        if (ctx && ctx->connectPending) {
            const bool stall = WithGlobal([](GlobalState& g) { return g.stallConnect; });
            if (!stall) {
                ctx->connectPending = false;
                ctx->state = PA_CONTEXT_READY;
                if (ctx->stateCb) {
                    ctx->stateCb(ctx, ctx->stateUserdata);
                }
            }
        }

        ctx = m->activeContext;
        pa_stream* stream = ctx ? ctx->activeStream : nullptr;
        if (stream && stream->connectPending && ctx->state == PA_CONTEXT_READY) {
            const bool stall = WithGlobal([](GlobalState& g) { return g.stallStream; });
            if (!stall) {
                stream->connectPending = false;
                stream->state = PA_STREAM_READY;
                stream->nextEmitAt = SteadyClock::now();
                if (stream->stateCb) {
                    stream->stateCb(stream, stream->stateUserdata);
                }
            }
        }

        ctx = m->activeContext;
        stream = ctx ? ctx->activeStream : nullptr;
        if (stream && stream->state == PA_STREAM_READY) {
            struct Snapshot {
                bool failRead;
                unsigned delayMs;
                unsigned chunkBytes;
                int16_t sample;
                bool emitHole;
            };
            const auto snap = WithGlobal([](GlobalState& g) {
                Snapshot s{g.failRead, g.readDelayMs, g.chunkBytes, g.readSampleValue,
                           g.emitHoleOnce};
                g.emitHoleOnce = false;
                return s;
            });

            if (snap.failRead) {
                ctx->lastErrno = PA_ERR_CONNECTIONTERMINATED;
                stream->state = PA_STREAM_FAILED;
                if (stream->stateCb) {
                    stream->stateCb(stream, stream->stateUserdata);
                }
            } else {
                const auto now = SteadyClock::now();
                if (now >= stream->nextEmitAt) {
                    FakeChunk chunk;
                    const size_t bytes = snap.chunkBytes > 0 ? snap.chunkBytes : 1024;
                    if (snap.emitHole) {
                        chunk.isHole = true;
                        chunk.holeBytes = bytes;
                    } else {
                        chunk.data.resize(bytes, 0);
                        size_t filled = 0;
                        while (filled + sizeof(int16_t) <= bytes) {
                            std::memcpy(chunk.data.data() + filled, &snap.sample, sizeof(int16_t));
                            filled += sizeof(int16_t);
                        }
                    }
                    stream->chunks.push_back(std::move(chunk));
                    stream->nextEmitAt = now + std::chrono::milliseconds(snap.delayMs);

                    if (stream->readCb) {
                        stream->readCb(stream, bytes, stream->readUserdata);
                    }
                }
                if (stream->nextEmitAt < nextWake) {
                    nextWake = stream->nextEmitAt;
                }
            }
        }

        if (m->stopRequested) break;

        // 模拟真实 pa_mainloop：进入 poll() 前释放锁，被 stopRequested 或新事件立即唤醒。
        m->lockHeld = false;
        m->lockOwner = std::thread::id{};
        m->wakeCv.wait_until(lk, nextWake, [m] {
            if (m->stopRequested) return true;
            if (m->activeContext && m->activeContext->connectPending) {
                const bool stall = WithGlobal([](GlobalState& g) { return g.stallConnect; });
                if (!stall) return true;
            }
            if (m->activeContext && m->activeContext->activeStream &&
                m->activeContext->activeStream->connectPending) {
                const bool stall = WithGlobal([](GlobalState& g) { return g.stallStream; });
                if (!stall) return true;
            }
            return false;
        });
        m->lockHeld = true;
        m->lockOwner = m->loopThreadId;
    }

    m->lockHeld = false;
    m->lockOwner = std::thread::id{};
}

} // namespace

extern "C" {

pa_threaded_mainloop* pa_threaded_mainloop_new(void) {
    auto* m = new pa_threaded_mainloop{};
    m->api.userdata = m;
    WithGlobal([](GlobalState& g) { ++g.mainloopNewCount; });
    return m;
}

void pa_threaded_mainloop_free(pa_threaded_mainloop* m) {
    if (!m) return;
    if (m->running || m->loopThread.joinable()) {
        RecordViolation();
        pa_threaded_mainloop_stop(m);
    }
    WithGlobal([](GlobalState& g) { ++g.mainloopFreeCount; });
    delete m;
}

int pa_threaded_mainloop_start(pa_threaded_mainloop* m) {
    if (!m) return -1;
    std::lock_guard<std::mutex> lk(m->lock);
    if (m->running) return -1;
    m->stopRequested = false;
    m->running = true;
    m->loopThread = std::thread(&RunMainloop, m);
    return 0;
}

void pa_threaded_mainloop_stop(pa_threaded_mainloop* m) {
    if (!m) return;
    const unsigned delayMs = WithGlobal([](GlobalState& g) { return g.stopDelayMs; });
    if (delayMs > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
    }
    {
        std::lock_guard<std::mutex> lk(m->lock);
        m->stopRequested = true;
    }
    m->wakeCv.notify_all();
    if (m->loopThread.joinable()) {
        m->loopThread.join();
    }
    m->running = false;
}

void pa_threaded_mainloop_lock(pa_threaded_mainloop* m) {
    if (!m) return;
    m->lock.lock();
    m->lockHeld = true;
    m->lockOwner = std::this_thread::get_id();
}

void pa_threaded_mainloop_unlock(pa_threaded_mainloop* m) {
    if (!m) return;
    m->lockHeld = false;
    m->lockOwner = std::thread::id{};
    m->lock.unlock();
}

pa_mainloop_api* pa_threaded_mainloop_get_api(pa_threaded_mainloop* m) {
    return m ? &m->api : nullptr;
}

pa_context* pa_context_new(pa_mainloop_api* mainloop, const char* name) {
    if (!mainloop || !mainloop->userdata) return nullptr;
    auto* ctx = new pa_context{};
    ctx->mainloop = static_cast<pa_threaded_mainloop*>(mainloop->userdata);
    ctx->appName = name ? name : "";
    WithGlobal([&](GlobalState& g) {
        ++g.contextNewCount;
        g.appName = ctx->appName;
    });
    return ctx;
}

void pa_context_unref(pa_context* c) {
    if (!c) return;
    if (c->mainloop) {
        c->mainloop->AssertLockedIfRunning();
        if (c->mainloop->activeContext == c) {
            c->mainloop->activeContext = nullptr;
        }
    }
    if (--c->refCount <= 0) {
        WithGlobal([](GlobalState& g) { ++g.contextFreeCount; });
        delete c;
    }
}

void pa_context_set_state_callback(pa_context* c, pa_context_notify_cb_t cb, void* userdata) {
    if (!c) return;
    if (c->mainloop) c->mainloop->AssertLockedIfRunning();
    c->stateCb = cb;
    c->stateUserdata = userdata;
}

int pa_context_connect(pa_context* c, const char* server, pa_context_flags_t flags,
                       const pa_spawn_api* api) {
    (void)server;
    (void)flags;
    (void)api;
    if (!c || !c->mainloop) return -1;
    c->mainloop->AssertLockedIfRunning();
    c->state = PA_CONTEXT_CONNECTING;
    c->connectPending = true;
    c->mainloop->activeContext = c;
    c->mainloop->wakeCv.notify_all();
    return 0;
}

void pa_context_disconnect(pa_context* c) {
    if (!c) return;
    if (c->mainloop) {
        c->mainloop->AssertLockedIfRunning();
        if (c->mainloop->activeContext == c) {
            c->mainloop->activeContext = nullptr;
        }
    }
    c->connectPending = false;
    c->state = PA_CONTEXT_TERMINATED;
}

pa_context_state_t pa_context_get_state(const pa_context* c) {
    return c ? c->state : PA_CONTEXT_UNCONNECTED;
}

int pa_context_errno(const pa_context* c) {
    return c ? c->lastErrno : PA_ERR_INVALID;
}

pa_stream* pa_stream_new(pa_context* c, const char* name, const pa_sample_spec* ss,
                         const pa_channel_map* map) {
    (void)map;
    if (!c) return nullptr;
    if (c->mainloop) c->mainloop->AssertLockedIfRunning();

    const bool failNew = WithGlobal([&](GlobalState& g) {
        ++g.streamNewCount;
        g.streamName = name ? name : "";
        g.haveSampleSpec = (ss != nullptr);
        if (ss) {
            g.sampleFormat = static_cast<int>(ss->format);
            g.sampleRate = ss->rate;
            g.channels = ss->channels;
        }
        return g.failNew;
    });
    if (failNew) {
        c->lastErrno = PA_ERR_INVALID;
        return nullptr;
    }

    auto* s = new pa_stream{};
    s->context = c;
    s->name = name ? name : "";
    return s;
}

void pa_stream_unref(pa_stream* s) {
    if (!s) return;
    if (s->context && s->context->mainloop) {
        s->context->mainloop->AssertLockedIfRunning();
    }
    if (s->context && s->context->activeStream == s) {
        s->context->activeStream = nullptr;
    }
    if (--s->refCount <= 0) {
        WithGlobal([](GlobalState& g) { ++g.streamFreeCount; });
        delete s;
    }
}

void pa_stream_set_state_callback(pa_stream* s, pa_stream_notify_cb_t cb, void* userdata) {
    if (!s) return;
    if (s->context && s->context->mainloop) {
        s->context->mainloop->AssertLockedIfRunning();
    }
    s->stateCb = cb;
    s->stateUserdata = userdata;
}

void pa_stream_set_read_callback(pa_stream* s, pa_stream_request_cb_t cb, void* userdata) {
    if (!s) return;
    if (s->context && s->context->mainloop) {
        s->context->mainloop->AssertLockedIfRunning();
    }
    s->readCb = cb;
    s->readUserdata = userdata;
}

int pa_stream_connect_record(pa_stream* s, const char* dev, const pa_buffer_attr* attr,
                             pa_stream_flags_t flags) {
    (void)attr;
    if (!s || !s->context || !s->context->mainloop) return -1;
    s->context->mainloop->AssertLockedIfRunning();

    WithGlobal([&](GlobalState& g) {
        g.direction = static_cast<int>(PA_STREAM_RECORD);
        g.devWasNull = (dev == nullptr);
        g.dev = dev ? dev : "";
        g.streamFlags = static_cast<int>(flags);
    });

    s->state = PA_STREAM_CREATING;
    s->connectPending = true;
    s->context->activeStream = s;
    s->context->mainloop->wakeCv.notify_all();
    return 0;
}

int pa_stream_disconnect(pa_stream* s) {
    if (!s) return -1;
    if (s->context && s->context->mainloop) {
        s->context->mainloop->AssertLockedIfRunning();
    }
    if (s->context && s->context->activeStream == s) {
        s->context->activeStream = nullptr;
    }
    s->connectPending = false;
    s->chunks.clear();
    s->hasPeeked = false;
    s->state = PA_STREAM_TERMINATED;
    return 0;
}

pa_stream_state_t pa_stream_get_state(const pa_stream* s) {
    return s ? s->state : PA_STREAM_UNCONNECTED;
}

int pa_stream_peek(pa_stream* p, const void** data, size_t* nbytes) {
    if (!p || !data || !nbytes) return -1;
    if (p->context && p->context->mainloop) {
        p->context->mainloop->AssertLockedIfRunning();
    }
    if (p->chunks.empty()) {
        *data = nullptr;
        *nbytes = 0;
        p->hasPeeked = false;
        return 0;
    }
    const auto& front = p->chunks.front();
    if (front.isHole) {
        *data = nullptr;
        *nbytes = front.holeBytes;
    } else {
        *data = front.data.data();
        *nbytes = front.data.size();
    }
    p->hasPeeked = true;
    return 0;
}

int pa_stream_drop(pa_stream* p) {
    if (!p) return -1;
    if (p->context && p->context->mainloop) {
        p->context->mainloop->AssertLockedIfRunning();
    }
    if (!p->hasPeeked || p->chunks.empty()) {
        RecordViolation();
        return -1;
    }
    p->chunks.pop_front();
    p->hasPeeked = false;
    WithGlobal([](GlobalState& g) { ++g.readCount; });
    return 0;
}

const char* pa_strerror(int error) {
    (void)error;
    return "fake pulse error";
}

// ── fakepulse_* 测试控制与观测接口 ─────────────────────────────────────

void fakepulse_reset(void) {
    WithGlobal([](GlobalState& g) {
        g.streamNewCount = 0;
        g.streamFreeCount = 0;
        g.contextNewCount = 0;
        g.contextFreeCount = 0;
        g.mainloopNewCount = 0;
        g.mainloopFreeCount = 0;
        g.readCount = 0;
        g.protocolViolations = 0;
        g.devWasNull = true;
        g.dev.clear();
        g.appName.clear();
        g.streamName.clear();
        g.direction = -1;
        g.streamFlags = 0;
        g.haveSampleSpec = false;
        g.sampleFormat = -1;
        g.sampleRate = 0;
        g.channels = 0;
        g.failNew = false;
        g.failRead = false;
        g.stallConnect = false;
        g.stallStream = false;
        g.readSampleValue = 0;
        g.readDelayMs = 2;
        g.chunkBytes = 1024;
        g.emitHoleOnce = false;
        g.stopDelayMs = 0;
    });
}

unsigned fakepulse_new_count(void) {
    return WithGlobal([](GlobalState& g) { return g.streamNewCount; });
}

unsigned fakepulse_free_count(void) {
    return WithGlobal([](GlobalState& g) { return g.streamFreeCount; });
}

unsigned fakepulse_context_new_count(void) {
    return WithGlobal([](GlobalState& g) { return g.contextNewCount; });
}

unsigned fakepulse_context_free_count(void) {
    return WithGlobal([](GlobalState& g) { return g.contextFreeCount; });
}

unsigned fakepulse_mainloop_new_count(void) {
    return WithGlobal([](GlobalState& g) { return g.mainloopNewCount; });
}

unsigned fakepulse_mainloop_free_count(void) {
    return WithGlobal([](GlobalState& g) { return g.mainloopFreeCount; });
}

unsigned fakepulse_read_count(void) {
    return WithGlobal([](GlobalState& g) { return g.readCount; });
}

unsigned fakepulse_protocol_violations(void) {
    return WithGlobal([](GlobalState& g) { return g.protocolViolations; });
}

int fakepulse_dev_is_null(void) {
    return WithGlobal([](GlobalState& g) { return g.devWasNull ? 1 : 0; });
}

const char* fakepulse_last_dev(void) {
    return WithGlobal([](GlobalState& g) -> const char* {
        NameBuffer() = g.dev;
        return NameBuffer().c_str();
    });
}

const char* fakepulse_app_name(void) {
    return WithGlobal([](GlobalState& g) -> const char* {
        NameBuffer() = g.appName;
        return NameBuffer().c_str();
    });
}

const char* fakepulse_stream_name(void) {
    return WithGlobal([](GlobalState& g) -> const char* {
        NameBuffer() = g.streamName;
        return NameBuffer().c_str();
    });
}

int fakepulse_stream_direction(void) {
    return WithGlobal([](GlobalState& g) { return g.direction; });
}

int fakepulse_stream_flags(void) {
    return WithGlobal([](GlobalState& g) { return g.streamFlags; });
}

int fakepulse_have_sample_spec(void) {
    return WithGlobal([](GlobalState& g) { return g.haveSampleSpec ? 1 : 0; });
}

int fakepulse_sample_format(void) {
    return WithGlobal([](GlobalState& g) { return g.sampleFormat; });
}

unsigned fakepulse_sample_rate(void) {
    return WithGlobal([](GlobalState& g) { return g.sampleRate; });
}

unsigned fakepulse_channels(void) {
    return WithGlobal([](GlobalState& g) { return g.channels; });
}

void fakepulse_set_fail_new(int fail) {
    WithGlobal([&](GlobalState& g) { g.failNew = (fail != 0); });
}

void fakepulse_set_fail_read(int fail) {
    WithGlobal([&](GlobalState& g) { g.failRead = (fail != 0); });
}

void fakepulse_set_stall_connect(int stall) {
    WithGlobal([&](GlobalState& g) { g.stallConnect = (stall != 0); });
}

void fakepulse_set_stall_stream(int stall) {
    WithGlobal([&](GlobalState& g) { g.stallStream = (stall != 0); });
}

void fakepulse_set_read_sample_value(int value) {
    WithGlobal([&](GlobalState& g) { g.readSampleValue = static_cast<int16_t>(value); });
}

void fakepulse_set_read_delay_ms(unsigned ms) {
    WithGlobal([&](GlobalState& g) { g.readDelayMs = ms; });
}

void fakepulse_set_chunk_bytes(unsigned bytes) {
    WithGlobal([&](GlobalState& g) { g.chunkBytes = bytes; });
}

void fakepulse_set_emit_hole(int emit) {
    WithGlobal([&](GlobalState& g) { g.emitHoleOnce = (emit != 0); });
}

void fakepulse_set_stop_delay_ms(unsigned ms) {
    WithGlobal([&](GlobalState& g) { g.stopDelayMs = ms; });
}

} // extern "C"
