// 通用工具：错误类型、字符串/编码转换、哈希、UUID。
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <utility>

namespace boy {

// 返回给读屏的非零错误码（读屏不统一解释，仅用于日志）。
enum ErrorCode : int {
    kOk = 0,
    kInvalidArg = 1,
    kUnsupported = 2,
    kNetwork = 3,
    kAuth = 4,
    kApi = 5,
    kTimeout = 6,
    kImage = 7,
    kCancelled = 8,
    kInternal = 99,
};

// 插件内部使用的异常，绝不跨 DLL 边界抛出；所有导出函数都必须捕获。
class PluginError : public std::exception {
public:
    PluginError(int code, std::wstring message)
        : code_(code), message_(std::move(message)) {}
    PluginError(int code, std::wstring message, int serviceCode)
        : code_(code), message_(std::move(message)), hasServiceCode_(true), serviceCode_(serviceCode) {}

    int code() const noexcept { return code_; }
    const std::wstring& message() const noexcept { return message_; }
    bool hasServiceCode() const noexcept { return hasServiceCode_; }
    int serviceCode() const noexcept { return serviceCode_; }
    const char* what() const noexcept override { return "boy::PluginError"; }

private:
    int code_;
    std::wstring message_;
    bool hasServiceCode_ = false;
    int serviceCode_ = 0;
};

std::wstring Utf8ToWide(const std::string& s);
std::string WideToUtf8(const std::wstring& s);

bool IsSpaceW(wchar_t c);
std::wstring TrimW(const std::wstring& s);
std::string TrimA(const std::string& s);
std::string ToLowerAscii(std::string s);

std::string Base64Encode(const void* data, size_t size);
std::string Sha1Hex(const void* data, size_t size);
std::string Sha256Hex(const void* data, size_t size);

// 生成小写带连字符的 UUID 字符串。
std::string NewUuid();
bool IsUuid(const std::string& s);

// 输出到调试器（DebugView），便于排查问题；不会写任何用户数据。
void DebugLog(const std::wstring& message);

}  // namespace boy
