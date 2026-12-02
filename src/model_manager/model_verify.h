#pragma once

// 受控模型的**单文件**校验原语（addon 与安装器共用的唯一实现，header-only）。
//
// 职责边界（刻意保持中性，不携带任何一方的状态枚举或文案）：
//   - 只判定 versionDir 下清单条目（relativePath/size/sha256Hex）对应的文件
//     是否存在、是否为普通文件、大小与 SHA-256 是否与清单一致；
//   - 不做清单合法性校验（角色/相对路径/摘要格式）——由调用方的 spec 校验保留；
//   - 不做受控目录链检查——由调用方的目录链逻辑保留（addon 的逐级 lstat、
//     安装器的 CheckDirChain）；
//   - 不读 install.json 等自报信息，清单是唯一权威。
//
// 状态映射由两侧薄封装各自完成：
//   - addon：Missing → NotInstalled，其余内容类失败 → Tampered，
//     打不开/读失败 → Unreadable（见 sherpa_model_verify.cpp）；
//   - 安装器：Missing/打不开/内容不符 → Tampered，读失败 → Unreadable
//     （见 installed_model.cpp）。

#include <cerrno>
#include <cstdint>
#include <functional>
#include <string>

#include <sys/stat.h>

#include "model_catalog.h"
#include "sha256.h"

namespace fcitx::model_manager {

/// 单文件校验的中性结果。
enum class FileVerifyState {
    /// 普通文件，大小与 SHA-256 均与清单一致。
    Ok = 0,
    /// 文件不存在（ENOENT/ENOTDIR）：尚未安装。
    Missing,
    /// 最终组件是符号链接（不是受控发布产物）。
    Symlink,
    /// 存在但不是普通文件（目录/FIFO/设备等）。
    NotRegular,
    /// lstat 失败且不是"不存在"（权限、路径异常）。
    LstatFailed,
    /// 是普通文件但无法以 O_NOFOLLOW 打开（权限、打开期间被替换）。
    OpenFailed,
    /// 大小与清单不符（会在读取内容前判定；size 为观测到的字节数）。
    SizeMismatch,
    /// 内容 SHA-256 与清单不符。
    DigestMismatch,
    /// 读取中途失败。
    ReadFailed,
    /// 调用方在哈希期间取消（未参与判定的文件不会被误报为通过）。
    Cancelled,
};

/// 稳定的英文名，用于日志与测试断言。
inline const char* FileVerifyStateName(FileVerifyState state) {
    switch (state) {
        case FileVerifyState::Ok: return "ok";
        case FileVerifyState::Missing: return "missing";
        case FileVerifyState::Symlink: return "symlink";
        case FileVerifyState::NotRegular: return "not_regular";
        case FileVerifyState::LstatFailed: return "lstat_failed";
        case FileVerifyState::OpenFailed: return "open_failed";
        case FileVerifyState::SizeMismatch: return "size_mismatch";
        case FileVerifyState::DigestMismatch: return "digest_mismatch";
        case FileVerifyState::ReadFailed: return "read_failed";
        case FileVerifyState::Cancelled: return "cancelled";
    }
    return "read_failed";
}

struct FileVerifyResult {
    FileVerifyState state = FileVerifyState::Missing;
    /// 失败时为目标清单条目的 relativePath（诊断用，不含用户可控路径）；
    /// 成功时为空。
    std::string relativePath;
    /// 实际字节数：Ok 为已读字节数；SizeMismatch 为观测到的字节数。
    uint64_t size = 0;
};

/// 校验 versionDir 下的单个清单文件。
///
/// 顺序与两侧既有实现一致：
///   1. lstat，区分"不存在"与"无法读取"；
///   2. 只接受普通文件（符号链接/目录/FIFO 都不是受控内容）；
///   3. 先按大小预检，不符时**不读取内容**（防止超大文件耗尽 I/O）；
///   4. O_NOFOLLOW|O_NONBLOCK 打开并哈希（DigestFile 的既有语义）；
///   5. 比对已读字节数与清单 sha256。
///
/// 调用方必须已校验 spec 的 relativePath/relative字段合法性并给出非空
/// versionDir；本函数只做防御性空值检查，不承担 spec 校验职责。
inline FileVerifyResult VerifyModelFile(
    const ModelFileSpec& file, const std::string& versionDir,
    const std::function<bool()>& cancelled = {}) {
    FileVerifyResult result;

    // 防御性：空路径无法拼出受控文件（正常调用方已在 spec 校验中拒绝）。
    if (versionDir.empty() || !file.relativePath ||
        file.relativePath[0] == '\0') {
        result.state = FileVerifyState::LstatFailed;
        return result;
    }

    const std::string path = versionDir + "/" + file.relativePath;

    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) {
        result.state = (errno == ENOENT || errno == ENOTDIR)
                           ? FileVerifyState::Missing
                           : FileVerifyState::LstatFailed;
        result.relativePath = file.relativePath;
        return result;
    }
    // 只接受普通文件：符号链接、目录、FIFO 都不是受控内容
    // （安装器发布的是解包后的常规文件）。
    if (!S_ISREG(st.st_mode)) {
        result.state = S_ISLNK(st.st_mode) ? FileVerifyState::Symlink
                                           : FileVerifyState::NotRegular;
        result.relativePath = file.relativePath;
        return result;
    }
    // 尺寸预检：不一致就不必哈希整个文件。
    result.size = static_cast<uint64_t>(st.st_size);
    if (result.size != file.size) {
        result.state = FileVerifyState::SizeMismatch;
        result.relativePath = file.relativePath;
        return result;
    }

    const FileDigestResult digest = DigestFile(path, file.size, cancelled);
    switch (digest.status) {
        case FileDigestStatus::Ok:
            break;
        case FileDigestStatus::Cancelled:
            result.state = FileVerifyState::Cancelled;
            result.relativePath = file.relativePath;
            return result;
        case FileDigestStatus::TooLarge:
            // 预检后文件被追加：仍按"大小不符"处理，不必读取内容。
            result.state = FileVerifyState::SizeMismatch;
            result.size = digest.size;
            result.relativePath = file.relativePath;
            return result;
        case FileDigestStatus::NotRegularFile:
            result.state = FileVerifyState::NotRegular;
            result.relativePath = file.relativePath;
            return result;
        case FileDigestStatus::OpenFailed:
            result.state = FileVerifyState::OpenFailed;
            result.relativePath = file.relativePath;
            return result;
        case FileDigestStatus::ReadFailed:
            result.state = FileVerifyState::ReadFailed;
            result.relativePath = file.relativePath;
            return result;
    }

    if (digest.size != file.size) {
        result.state = FileVerifyState::SizeMismatch;
        result.size = digest.size;
        result.relativePath = file.relativePath;
        return result;
    }
    // 空摘要视为不匹配（正常调用方已在 spec 校验中拒绝非法摘要）。
    if (!file.sha256Hex || ToHex(digest.digest) != file.sha256Hex) {
        result.state = FileVerifyState::DigestMismatch;
        result.relativePath = file.relativePath;
        return result;
    }

    result.state = FileVerifyState::Ok;
    result.size = digest.size;
    return result;
}

} // namespace fcitx::model_manager
