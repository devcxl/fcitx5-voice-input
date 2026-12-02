#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace fcitx {

/// multipart/form-data 的一个文本字段（name + value）。
struct TextPart {
    std::string name;
    std::string value;
};

/// 构造 multipart/form-data 请求体（header-only，无 I/O、无状态）。
///
/// 字节布局与既有 OpenAI / DeepSeek 上传实现保持逐字节一致：
/// 每个文本字段输出
/// `--boundary\r\nContent-Disposition: form-data; name="<name>"\r\n\r\n<value>\r\n`，
/// 文件字段输出
/// `--boundary\r\nContent-Disposition: form-data; name="file"; filename="<filename>"\r\n`
/// `Content-Type: <contentType>\r\n\r\n<data>`，
/// 最后以 `\r\n--boundary--\r\n` 收尾。
///
/// 文件字段固定名为 `file`（OpenAI Whisper / DeepSeek ASR 的约定）；
/// 各端点需要发送哪些文本字段由调用方通过 `fields` 决定（顺序即字节顺序）。
inline std::string BuildMultipartBody(const std::string& boundary,
                                      const std::vector<TextPart>& fields,
                                      const std::vector<uint8_t>& fileData,
                                      const std::string& filename,
                                      const std::string& contentType) {
    std::ostringstream header;
    for (const TextPart& field : fields) {
        header << "--" << boundary << "\r\n"
               << "Content-Disposition: form-data; name=\"" << field.name
               << "\"\r\n\r\n"
               << field.value << "\r\n";
    }
    header << "--" << boundary << "\r\n"
           << "Content-Disposition: form-data; name=\"file\"; filename=\""
           << filename << "\"\r\n"
           << "Content-Type: " << contentType << "\r\n\r\n";

    std::string body = header.str();
    // 预留文件数据与结束 boundary 的空间，避免追加时二次扩容。
    body.reserve(body.size() + fileData.size() + boundary.size() + 8);
    if (!fileData.empty()) {
        body.append(reinterpret_cast<const char*>(fileData.data()),
                    fileData.size());
    }
    body += "\r\n--" + boundary + "--\r\n";
    return body;
}

} // namespace fcitx
