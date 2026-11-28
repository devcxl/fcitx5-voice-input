#include "sherpa_paths.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include <fcitx-utils/log.h>

#include "model_paths.h"

namespace fcitx {

namespace {

namespace fsys = std::filesystem;

bool IsFile(const std::string& path) {
    std::error_code ec;
    return fsys::is_regular_file(path, ec);
}

} // namespace

std::string ResolveSherpaHotwordsFile(const std::string& configured,
                                      const char* logTag) {
    if (!configured.empty()) {
        if (IsFile(configured) && std::ifstream(configured)) return configured;
        FCITX_WARN() << "[" << logTag
                     << "] 配置的热词文件不存在或不可读取，已忽略: " << configured;
        return {};
    }

    // 与受控模型共用同一份 XDG 规则（相对 XDG_DATA_HOME 按 spec 忽略）。
    const std::string userShare = model_manager::DataHomeDir();
    if (!userShare.empty()) {
        const fsys::path candidate =
            fsys::path(userShare) / "fcitx5/voice-input/hotwords.txt";
        if (IsFile(candidate.string()) && std::ifstream(candidate)) {
            return candidate.string();
        }
    }

    if (const char* home = std::getenv("HOME"); home && *home) {
        const fsys::path candidate = fsys::path(home) / ".config/fcitx5/hotwords.txt";
        if (IsFile(candidate.string()) && std::ifstream(candidate)) {
            return candidate.string();
        }
    }

    return {};
}


namespace {

bool DecodeUtf8(const std::string& s, size_t i, uint32_t* cp, size_t* len) {
    const auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) {
        *cp = b0;
        *len = 1;
        return true;
    }
    size_t n = 0;
    uint32_t v = 0;
    if ((b0 & 0xE0) == 0xC0) {
        n = 2;
        v = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
        n = 3;
        v = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
        n = 4;
        v = b0 & 0x07;
    } else {
        *cp = b0;
        *len = 1;
        return false;
    }
    if (i + n > s.size()) {
        *cp = b0;
        *len = 1;
        return false;
    }
    for (size_t k = 1; k < n; ++k) {
        const auto b = static_cast<unsigned char>(s[i + k]);
        if ((b & 0xC0) != 0x80) {
            *cp = b0;
            *len = 1;
            return false;
        }
        v = (v << 6) | (b & 0x3F);
    }
    *cp = v;
    *len = n;
    return true;
}

bool IsHan(uint32_t cp) {
    return (cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF) ||
           (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0x20000 && cp <= 0x2FA1F);
}

std::string FirstField(const std::string& line) {
    const auto pos = line.find_first_of(" \t");
    return pos == std::string::npos ? line : line.substr(0, pos);
}

bool IsSingleHanToken(const std::string& token, bool prefixed) {
    size_t i = 0;
    if (prefixed) {
        static constexpr char kPrefix[] = "\xE2\x96\x81"; // ▁
        if (token.size() < 4 || token.compare(0, 3, kPrefix) != 0) return false;
        i = 3;
    }
    if (i >= token.size()) return false;
    uint32_t cp = 0;
    size_t len = 0;
    if (!DecodeUtf8(token, i, &cp, &len)) return false;
    return i + len == token.size() && IsHan(cp);
}

/// 汉字逐字拆词；保留行尾 ":score"；空行返回空串。
std::string NormalizeHotwordLine(const std::string& line) {
    std::string body = line;
    std::string score;

    const auto lastSpace = body.find_last_of(" \t");
    const std::string lastToken =
        lastSpace == std::string::npos ? body : body.substr(lastSpace + 1);
    if (!lastToken.empty() && lastToken[0] == ':') {
        score = lastToken;
        body = lastSpace == std::string::npos ? std::string{}
                                              : body.substr(0, lastSpace);
    }

    std::vector<std::string> words;
    std::string asciiRun;

    auto flushAscii = [&]() {
        if (!asciiRun.empty()) {
            words.push_back(asciiRun);
            asciiRun.clear();
        }
    };

    for (size_t i = 0; i < body.size();) {
        const auto b = static_cast<unsigned char>(body[i]);
        if (b == ' ' || b == '\t' || b == '\r' || b == '\n') {
            flushAscii();
            ++i;
            continue;
        }
        uint32_t cp = 0;
        size_t len = 1;
        if (!DecodeUtf8(body, i, &cp, &len)) {
            asciiRun.push_back(body[i]);
            ++i;
            continue;
        }
        if (IsHan(cp)) {
            flushAscii();
            words.emplace_back(body.substr(i, len));
        } else {
            // X-ASR 英文词表全为大写（如 ▁OPEN、▁FRONT），ASCII 小写转大写
            // 以便中英混合热词（如 OpenAI）能被 BPE 编码命中而非退化为 <unk>。
            if (len == 1 && b >= 'a' && b <= 'z') {
                asciiRun.push_back(static_cast<char>(b - 'a' + 'A'));
            } else {
                asciiRun.append(body.substr(i, len));
            }
        }
        i += len;
    }
    flushAscii();

    if (words.empty()) return {};

    std::string out;
    for (size_t k = 0; k < words.size(); ++k) {
        if (k) out.push_back(' ');
        out += words[k];
    }
    if (!score.empty()) {
        out.push_back(' ');
        out += score;
    }
    return out;
}

std::string UserCacheDir() {
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg) return xdg;
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::string(home) + "/.cache";
    }
    return {};
}

/// 原子写入用户缓存目录内的派生文件（0600 权限，独立临时文件名防并发覆盖）。
std::string WriteCacheFileAtomic(const std::string& filename,
                                 const std::string& content,
                                 const char* logTag) {
    const std::string cacheDir = UserCacheDir();
    if (cacheDir.empty()) {
        FCITX_WARN() << "[" << logTag << "] 无法确定缓存目录";
        return {};
    }

    std::error_code ec;
    const fsys::path dir = fsys::path(cacheDir) / "fcitx5/voice-input";
    fsys::create_directories(dir, ec);
    if (ec) {
        FCITX_WARN() << "[" << logTag << "] 无法创建缓存目录 " << dir.string()
                     << ": " << ec.message();
        return {};
    }

    static std::atomic<uint64_t> seq{0};
    const uint64_t id = seq.fetch_add(1, std::memory_order_relaxed);
    const fsys::path target = dir / filename;
    const fsys::path temp = dir / (filename + ".tmp." +
                                   std::to_string(::getpid()) + "." +
                                   std::to_string(id));
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            FCITX_WARN() << "[" << logTag << "] 无法写入 " << temp.string();
            return {};
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out) {
            FCITX_WARN() << "[" << logTag << "] 写入缓存文件失败: " << temp.string();
            fsys::remove(temp, ec);
            return {};
        }
    }
    ::chmod(temp.c_str(), S_IRUSR | S_IWUSR);
    fsys::rename(temp, target, ec);
    if (ec) {
        fsys::remove(temp, ec);
        FCITX_WARN() << "[" << logTag << "] 无法发布缓存文件 " << target.string()
                     << ": " << ec.message();
        return {};
    }
    ::chmod(target.c_str(), S_IRUSR | S_IWUSR);
    return target.string();
}

bool IsByteFallbackToken(const std::string& token) {
    return token.size() == 6 && token.compare(0, 3, "<0x") == 0 &&
           token.back() == '>';
}

bool IsPenaltySpecialToken(const std::string& token) {
    // 单字符 "▁" 必须给负分：否则在 Ssentencepiece 的 DP 里，
    // 它会把 "▁汉字" 拆成 "▁" + 三个 "<unk>"。
    return token == "<blk>" || token == "<sos/eos>" || token == "<unk>" ||
           token == "\xE2\x96\x81" || token == "#0" || token == "#1";
}

} // namespace

HotwordEncoding DetectHotwordEncoding(const std::string& tokensPath) {
    std::ifstream in(tokensPath);
    if (!in) return HotwordEncoding::Bpe;

    bool sawBareHan = false;
    bool sawPrefixedHan = false;
    std::string line;
    while (std::getline(in, line)) {
        const std::string token = FirstField(line);
        if (token.empty()) continue;
        if (IsSingleHanToken(token, /*prefixed=*/false)) {
            sawBareHan = true;
            break;
        }
        if (!sawPrefixedHan && IsSingleHanToken(token, /*prefixed=*/true)) {
            sawPrefixedHan = true;
        }
    }

    if (sawBareHan) return HotwordEncoding::CjkChar;
    if (sawPrefixedHan) return HotwordEncoding::BpePrefixed;
    return HotwordEncoding::Bpe;
}

std::string PrepareSherpaBpeVocab(const std::string& tokensPath,
                                  const char* logTag) {
    if (!IsFile(tokensPath)) {
        FCITX_WARN() << "[" << logTag << "] 词表文件不存在，无法生成 bpe_vocab: "
                     << tokensPath;
        return {};
    }

    std::ifstream in(tokensPath);
    if (!in) {
        FCITX_WARN() << "[" << logTag << "] 无法读取词表文件: " << tokensPath;
        return {};
    }

    // 使用 classic locale 固定小数点为 '.'，避免受系统区域设置（如逗号小数点）影响。
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(4);

    size_t entries = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.find_first_not_of(" \t\r\n") == std::string::npos) continue;
        std::istringstream iss(line);
        std::string token;
        int64_t id = 0;
        if (!(iss >> token >> id)) {
            FCITX_WARN() << "[" << logTag << "] 词表格式无效，已关闭热词: "
                         << tokensPath;
            return {};
        }

        double score = 0.0;
        if (IsPenaltySpecialToken(token)) {
            score = -1000.0;
        } else if (IsByteFallbackToken(token)) {
            score = -500.0;
        } else {
            // 偏好最长匹配与最少切分（每切一段扣 10 分），同长度高频（小 ID）优先；
            // 分值恒正（单字节 >= 90），绝不退化为 Ssentencepiece 的 0 分未匹配路径。
            score = static_cast<double>(token.size()) * 100.0 - 10.0 -
                    static_cast<double>(id) * 0.0001;
        }
        out << token << ' ' << score << '\n';
        ++entries;
    }

    if (entries == 0) {
        FCITX_WARN() << "[" << logTag << "] 词表文件为空，已关闭热词: "
                     << tokensPath;
        return {};
    }

    const std::string path =
        WriteCacheFileAtomic("bpe-vocab.txt", out.str(), logTag);
    if (path.empty()) return {};

    FCITX_INFO() << "[" << logTag << "] 已从 tokens.txt 派生 bpe_vocab: " << path
                 << " entries=" << entries;
    return path;
}

std::string PrepareSherpaHotwordsFile(const std::string& hotwordsPath,
                                      HotwordEncoding encoding,
                                      const char* logTag) {
    // 交给 sherpa 的热词路径必须是可读且非空的普通文件：sherpa 的
    // InitHotwords() 在 OpenInputFile 失败时走 SHERPA_ONNX_EXIT(-1)，
    // 即 _Exit 直接终止宿主 fcitx5 进程（issue #82），try/catch 拦不住。
    // 三种编码共用同一道前置校验，失败一律返回空串让调用方退回
    // greedy_search；不能只在 BpePrefixed 分支里检查。
    if (!IsFile(hotwordsPath)) {
        FCITX_WARN() << "[" << logTag << "] 热词文件不存在，已关闭热词: "
                     << hotwordsPath;
        return {};
    }

    std::ifstream in(hotwordsPath);
    if (!in) {
        FCITX_WARN() << "[" << logTag << "] 无法读取热词文件: " << hotwordsPath;
        return {};
    }

    std::string line;

    if (encoding != HotwordEncoding::BpePrefixed) {
        // 其余编码原样交给 sherpa，但仍要求文件含至少一条非空白行：空热词表
        // 只会让 sherpa 白建一个用不上的 modified_beam_search 上下文图。
        size_t nonEmptyLines = 0;
        while (std::getline(in, line)) {
            if (line.find_first_not_of(" \t\r\n") != std::string::npos) {
                ++nonEmptyLines;
            }
        }
        if (nonEmptyLines == 0) {
            FCITX_WARN() << "[" << logTag << "] 热词文件为空，已关闭热词: "
                         << hotwordsPath;
            return {};
        }
        return hotwordsPath;
    }

    std::string normalized;
    size_t lines = 0;
    while (std::getline(in, line)) {
        const std::string one = NormalizeHotwordLine(line);
        if (one.empty()) continue;
        normalized += one;
        normalized.push_back('\n');
        ++lines;
    }
    if (lines == 0) {
        FCITX_WARN() << "[" << logTag << "] 热词文件为空，已关闭热词: "
                     << hotwordsPath;
        return {};
    }

    const std::string path =
        WriteCacheFileAtomic("hotwords-bpe.txt", normalized, logTag);
    if (path.empty()) return {};

    FCITX_INFO() << "[" << logTag << "] 热词按汉字逐字拆分: " << path
                 << " lines=" << lines;
    return path;
}

} // namespace fcitx

