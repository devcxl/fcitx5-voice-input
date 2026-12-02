#pragma once

// 测试共用的文件系统/环境变量工具（不依赖任何测试框架）。
//
// 只放 model_manager 夹具与 XDG 沙箱夹具语义一致的部分：
//   * mkdtemp 唯一临时目录（TMPDIR 缺失回退 /tmp）、静默清理；
//   * 文本读写（打不开的文件读作空串，写失败返回 false）；
//   * 环境变量保存/恢复。
// 目录布局、权限位、fcitx 路径解析等各自不同的语义留在原头文件中。

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

namespace test_support {

namespace fs = std::filesystem;

/// 在临时目录下用 mkdtemp 创建唯一目录；失败抛异常（调用方本就会失败退出）。
inline std::string MakeUniqueTempDir(const std::string& prefix) {
    const char* tmp = std::getenv("TMPDIR");
    const std::string pattern = std::string(tmp && *tmp ? tmp : "/tmp") + "/" +
                                prefix + "XXXXXX";
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    if (!::mkdtemp(buffer.data())) {
        throw std::runtime_error("mkdtemp failed");
    }
    return buffer.data();
}

/// 静默删除目录树：清理路径（如析构）绝不抛异常，也不触碰调用方未创建的路径。
inline void RemoveAllQuietly(const fs::path& path) {
    if (path.empty()) return;
    std::error_code error;
    fs::remove_all(path, error);
}

/// 以二进制截断写文本；文件打不开或写入失败返回 false。
inline bool WriteTextFile(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out << text;
    return out.good();
}

/// 读文本；文件打不开时返回空串。
inline std::string ReadTextFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return {};
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

/// 环境变量保存/恢复，避免用例之间互相污染。
class EnvGuard {
public:
    EnvGuard(std::initializer_list<const char*> names) : names_(names) {
        for (const char* name : names_) {
            if (const char* v = std::getenv(name)) {
                saved_.emplace_back(name, std::string(v));
            } else {
                saved_.emplace_back(name, std::optional<std::string>{});
            }
        }
    }

    ~EnvGuard() {
        for (const auto& [name, value] : saved_) {
            if (value) {
                ::setenv(name.c_str(), value->c_str(), 1);
            } else {
                ::unsetenv(name.c_str());
            }
        }
    }

private:
    std::vector<const char*> names_;
    std::vector<std::pair<std::string, std::optional<std::string>>> saved_;
};

} // namespace test_support
