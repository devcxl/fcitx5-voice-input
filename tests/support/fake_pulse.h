#pragma once

// 测试专用假 libpulse（issue #54 路由 + issue #95 异步有界停止回归）。
//
// 构建为独立共享库 `libpulse.so.0`，只存在于构建目录。测试子进程通过
// LD_LIBRARY_PATH 加载它，从而在**真实**的 dlopen 边界上运行
// `PulseAudioCapture::Start/Stop`——不新增生产侧依赖注入层。
//
// 导出的 pa_* 符号使用 SDK 头文件中的精确签名（见 fake_pulse.cpp 直接包含
// <pulse/pulseaudio.h> 定义），并额外导出本文件声明的 `fakepulse_*` 控制接口。
// 测试通过 dlopen 该库并 dlsym 下列符号获得控制权（或由 pipeline 测试链接）。
//
// 除参数快照与故障注入外，假库还内置 libpulse 线程契约哨兵：
// 若在 mainloop 运行期间未持锁跨线程操作 context/stream、未 stop 即 free
// mainloop、或对空 buffer 调用 pa_stream_drop，均记入 protocol_violations。

#include <pulse/def.h>

extern "C" {

// 清零所有计数与快照，并恢复默认参数（帧间隔 2ms、1024 字节分片、采样值 0）。
void fakepulse_reset(void);

// 生命周期与读写计数。
unsigned fakepulse_new_count(void);          // pa_stream_new 次数
unsigned fakepulse_free_count(void);         // pa_stream_unref 归零释放次数
unsigned fakepulse_context_new_count(void);
unsigned fakepulse_context_free_count(void);
unsigned fakepulse_mainloop_new_count(void);
unsigned fakepulse_mainloop_free_count(void);
unsigned fakepulse_read_count(void);         // 成功 peek+drop 的分片次数
unsigned fakepulse_protocol_violations(void); // 线程/锁/API 契约违规次数

// 最近一次建流的参数快照。
int fakepulse_dev_is_null(void);              // 1 表示 dev 参数为 NULL（委托路由）
const char* fakepulse_last_dev(void);         // dev 文本，NULL 时为空串
const char* fakepulse_app_name(void);         // pa_context_new 的应用名
const char* fakepulse_stream_name(void);      // pa_stream_new 的流名
int fakepulse_stream_direction(void);         // 录制流为 PA_STREAM_RECORD
int fakepulse_stream_flags(void);             // pa_stream_connect_record flags
int fakepulse_have_sample_spec(void);         // 1 表示 ss 非 NULL
int fakepulse_sample_format(void);            // pa_sample_format_t
unsigned fakepulse_sample_rate(void);         // ss->rate
unsigned fakepulse_channels(void);            // ss->channels

// 可控输入与故障注入。
void fakepulse_set_fail_new(int fail);        // 非 0 时 pa_stream_new 返回 NULL
void fakepulse_set_fail_read(int fail);       // 非 0 时流进入失败/peek 失败
void fakepulse_set_stall_connect(int stall);  // 非 0 时 context 永不 READY（模拟服务挂死）
void fakepulse_set_stall_stream(int stall);   // 非 0 时 stream 永不 READY
void fakepulse_set_read_sample_value(int value);  // 每次推送的 int16 采样值
void fakepulse_set_read_delay_ms(unsigned ms);    // 两次音频推送之间的间隔（可设 5000ms 模拟设备挂起）
void fakepulse_set_chunk_bytes(unsigned bytes);   // 每次 peek 返回的字节数（默认 1024）
void fakepulse_set_emit_hole(int emit);           // 非 0 时下次 peek 返回 hole (data=NULL, nbytes>0)
void fakepulse_set_stop_delay_ms(unsigned ms);    // pa_threaded_mainloop_stop 模拟耗时（用于 timing 测试）

} // extern "C"
