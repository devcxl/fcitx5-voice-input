#include "installed_model.h"

#include <filesystem>
#include <system_error>

#include <fcntl.h>
#include <unistd.h>

#include <json/json.h>

#include "fs_safe.h"
#include "model_paths.h"
#include "model_verify.h"

namespace fcitx::model_manager {

const char* InstalledStateName(InstalledState state) {
    switch (state) {
        case InstalledState::Absent: return "absent";
        case InstalledState::Valid: return "valid";
        case InstalledState::Tampered: return "tampered";
        case InstalledState::Unreadable: return "unreadable";
    }
    return "unreadable";
}

InstalledCheck CheckInstalledModel(const ModelSpec& spec,
                                   const std::string& versionDir,
                                   const std::function<bool()>& cancelled) {
    InstalledCheck check;

    // 取消优先：调用方要求中止时不做任何 I/O。
    if (cancelled && cancelled()) {
        check.cancelled = true;
        check.detail = "校验已取消";
        return check;
    }

    if (versionDir.empty()) {
        check.state = InstalledState::Unreadable;
        check.detail = "版本目录为空";
        return check;
    }

    // 受控路径约束：从 models 这一级开始逐级拒绝符号链接（与 addon 侧一致），
    // 而 XDG_DATA_HOME 及其上层（含 fcitx5、voice-input）允许是用户的符号链接。
    const std::string parent = ModelsParentDir();
    if (!parent.empty() && versionDir.size() > parent.size() + 1 &&
        versionDir.compare(0, parent.size(), parent) == 0 &&
        versionDir[parent.size()] == '/') {
        const std::string relative = versionDir.substr(parent.size() + 1);
        std::string bad;
        const ChainStatus chain = CheckDirChain(parent, relative, &bad);
        if (chain == ChainStatus::Symlink) {
            check.state = InstalledState::Unreadable;
            check.detail = "模型路径包含符号链接: " + bad;
            return check;
        }
        if (chain == ChainStatus::NotDirectory) {
            check.state = InstalledState::Unreadable;
            check.detail = "模型路径中包含非目录: " + bad;
            return check;
        }
        if (chain == ChainStatus::IoError) {
            check.state = InstalledState::Unreadable;
            check.detail = "无法检查模型路径: " + bad;
            return check;
        }
        if (chain == ChainStatus::Missing) {
            check.state = InstalledState::Absent;
            check.detail = "版本目录不存在";
            return check;
        }
    }

    std::error_code ec;
    const auto status = std::filesystem::symlink_status(versionDir, ec);
    if (ec || status.type() == std::filesystem::file_type::not_found) {
        check.state = InstalledState::Absent;
        check.detail = "版本目录不存在";
        return check;
    }
    // 符号链接冒充版本目录 → 视为不可读，绝不跟随。
    if (std::filesystem::is_symlink(status)) {
        check.state = InstalledState::Unreadable;
        check.detail = "版本目录是符号链接";
        return check;
    }
    if (!std::filesystem::is_directory(status)) {
        check.state = InstalledState::Unreadable;
        check.detail = "版本路径不是目录";
        return check;
    }

    for (size_t i = 0; i < spec.fileCount; ++i) {
        const ModelFileSpec& want = spec.files[i];
        if (!IsSafeRelativePath(want.relativePath)) {
            check.state = InstalledState::Unreadable;
            check.detail = std::string("清单文件名不安全: ") + want.relativePath;
            return check;
        }

        // 文件级规则（存在性/普通文件/尺寸/SHA-256）由共享 helper 提供；
        // 以清单声明的字节数为硬上限：异常大的文件在读取内容前就被拒绝。
        const FileVerifyResult result =
            VerifyModelFile(want, versionDir, cancelled);
        if (result.state == FileVerifyState::Ok) continue;

        if (result.state == FileVerifyState::Cancelled) {
            check.cancelled = true;
            check.detail = "校验已取消";
            return check;
        }

        // 失败文件统一由 helper 回报；此处仅做安装器状态映射。
        check.badFile = result.relativePath;
        switch (result.state) {
            case FileVerifyState::Ok:
            case FileVerifyState::Cancelled:
                // 上面已处理；此处仅为穷尽 switch。
                break;
            case FileVerifyState::Missing:
            case FileVerifyState::Symlink:
            case FileVerifyState::LstatFailed:
            case FileVerifyState::OpenFailed:
                // 缺失与"打不开"都归为 tampered：从调用方看模型不可用，
                // badFile/detail 已足够定位。
                check.state = InstalledState::Tampered;
                check.detail = std::string("缺少或无法以普通文件打开: ") +
                               result.relativePath;
                return check;
            case FileVerifyState::NotRegular:
                check.state = InstalledState::Tampered;
                check.detail = std::string("不是普通文件: ") +
                               result.relativePath;
                return check;
            case FileVerifyState::SizeMismatch:
                check.state = InstalledState::Tampered;
                if (result.size > want.size) {
                    check.detail = std::string("文件大于清单声明的大小: ") +
                                   result.relativePath;
                } else {
                    check.detail = std::string("大小不符: ") +
                                   result.relativePath + "（期望 " +
                                   std::to_string(want.size) + "，实际 " +
                                   std::to_string(result.size) + "）";
                }
                return check;
            case FileVerifyState::DigestMismatch:
                check.state = InstalledState::Tampered;
                check.detail = std::string("摘要不符: ") +
                               result.relativePath;
                return check;
            case FileVerifyState::ReadFailed:
                check.state = InstalledState::Unreadable;
                check.detail = std::string("读取失败: ") +
                               result.relativePath;
                return check;
        }
    }

    check.state = InstalledState::Valid;
    check.detail = "校验通过";
    return check;
}

/// 写不可信 marker。仅供快速否定与人类排查；校验一律以清单为准。
bool WriteInstallMarker(const ModelSpec& spec, const std::string& versionDir) {
    Json::Value root(Json::objectValue);
    root["schema"] = 1;
    root["trusted"] = false;
    root["note"] = "informational only; verify against built-in catalog";
    root["id"] = spec.id;
    root["version"] = spec.version;
    root["backendId"] = spec.backendId;
    root["streaming"] = spec.streaming;
    root["archiveSha256"] = spec.archiveSha256Hex;
    root["archiveSize"] = static_cast<Json::UInt64>(spec.archiveSize);

    Json::Value files(Json::arrayValue);
    for (size_t i = 0; i < spec.fileCount; ++i) {
        const ModelFileSpec& f = spec.files[i];
        Json::Value entry(Json::objectValue);
        entry["role"] = f.role;
        entry["relativePath"] = f.relativePath;
        entry["sha256"] = f.sha256Hex;
        entry["size"] = static_cast<Json::UInt64>(f.size);
        files.append(entry);
    }
    root["files"] = files;

    Json::StreamWriterBuilder builder;
    builder["indentation"] = "  ";
    builder["emitUTF8"] = true;
    std::string json = Json::writeString(builder, root);
    // 与旧格式一致：文件以单个换行结尾（writeString 是否自带换行依实现而定）。
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) {
        json.pop_back();
    }
    json.push_back('\n');

    const std::string marker = InstallMarkerPath(versionDir);
    const std::string temp = marker + ".tmp";
    const int fd = ::open(temp.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW,
                          0644);
    if (fd < 0) return false;

    if (!WriteAllFd(fd, json.data(), json.size())) {
        ::close(fd);
        ::unlink(temp.c_str());
        return false;
    }
    const bool synced = ::fsync(fd) == 0;
    ::close(fd);
    if (!synced) {
        ::unlink(temp.c_str());
        return false;
    }
    if (::rename(temp.c_str(), marker.c_str()) != 0) {
        ::unlink(temp.c_str());
        return false;
    }
    return true;
}

} // namespace fcitx::model_manager
