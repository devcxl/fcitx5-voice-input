#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "asr/protocol/deepseek_protocol.h"
#include "asr/utils/wav_encoder.h"

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << message << '\n';
    return condition;
}

bool Contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

bool EndsWith(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) ==
               0;
}

bool TestMultipartBodyShape() {
    const std::vector<uint8_t> wav = {0x00, 0x01, 0xFE, 0xFF};
    const std::string body =
        fcitx::deepseek_protocol::BuildMultipartBody(wav, "TESTBOUNDARY");

    return Check(body.rfind("--TESTBOUNDARY\r\n", 0) == 0,
                 "body must start with the boundary") &&
           Check(Contains(body,
                          "Content-Disposition: form-data; name=\"file\"; "
                          "filename=\"audio.wav\"\r\n"),
                 "file field required") &&
           Check(Contains(body, "Content-Type: audio/wav\r\n\r\n"),
                 "wav content type required") &&
           Check(Contains(body, std::string("\x00\x01\xFE\xFF", 4)),
                 "audio bytes must be embedded verbatim") &&
           Check(EndsWith(body, "\r\n--TESTBOUNDARY--\r\n"),
                 "body must end with the closing boundary") &&
           Check(!Contains(body, "name=\"model\""),
                 "model field must not be sent") &&
           Check(!Contains(body, "name=\"language\""),
                 "language field must not be sent");
}

bool TestEmptyAudioStillWellFormed() {
    const std::string body =
        fcitx::deepseek_protocol::BuildMultipartBody({}, "B");
    return Check(body.rfind("--B\r\n", 0) == 0,
                 "empty body must still start") &&
           Check(EndsWith(body, "\r\n--B--\r\n"),
                 "empty body must still close");
}

bool TestWavEncoding() {
    // 4 samples: 0.0, 0.5, -0.5, 1.0
    const float samples[] = {0.0f, 0.5f, -0.5f, 1.0f};
    const std::vector<uint8_t> wav = fcitx::FloatPcmToWav(samples, 4);

    auto u16At = [&](size_t offset) {
        uint16_t value;
        std::memcpy(&value, wav.data() + offset, sizeof(value));
        return value;
    };
    auto u32At = [&](size_t offset) {
        uint32_t value;
        std::memcpy(&value, wav.data() + offset, sizeof(value));
        return value;
    };
    auto sampleAt = [&](size_t index) {
        int16_t value;
        std::memcpy(&value, wav.data() + 44 + index * sizeof(int16_t),
                    sizeof(value));
        return value;
    };

    return Check(wav.size() == 44 + 4 * sizeof(int16_t),
                 "wav size = header + 4 int16 samples") &&
           Check(std::memcmp(wav.data(), "RIFF", 4) == 0,
                 "RIFF magic required") &&
           Check(std::memcmp(wav.data() + 8, "WAVE", 4) == 0,
                 "WAVE magic required") &&
           Check(u16At(20) == 1, "PCM audio format required") &&
           Check(u16At(22) == 1, "mono channel required") &&
           Check(u32At(24) == 16000, "16kHz sample rate required") &&
           Check(u16At(34) == 16, "16-bit samples required") &&
           Check(u32At(40) == 4 * sizeof(int16_t),
                 "data size must match 4 int16 samples") &&
           Check(u32At(4) == 36 + 4 * sizeof(int16_t),
                 "RIFF size must be header-8 + data") &&
           Check(sampleAt(0) == 0, "0.0 must encode as 0") &&
           Check(sampleAt(1) == 16383, "0.5 must encode as 16383") &&
           Check(sampleAt(2) == -16383, "-0.5 must encode as -16383") &&
           Check(sampleAt(3) == 32767, "1.0 must clamp to int16 max");
}

} // namespace

int main() {
    const bool ok = TestMultipartBodyShape() &&
                    TestEmptyAudioStillWellFormed() && TestWavEncoding();
    if (!ok) return 1;
    std::cout << "deepseek_protocol_test passed\n";
    return 0;
}
