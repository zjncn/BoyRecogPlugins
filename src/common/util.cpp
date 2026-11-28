#include "util.h"

#include <windows.h>
#include <bcrypt.h>
#include <rpc.h>

#include <vector>

namespace boy {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n);
    return out;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n, nullptr, nullptr);
    return out;
}

bool IsSpaceW(wchar_t c) {
    WORD type = 0;
    if (GetStringTypeW(CT_CTYPE1, &c, 1, &type)) {
        return (type & C1_SPACE) != 0;
    }
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
}

std::wstring TrimW(const std::wstring& s) {
    size_t b = 0, e = s.size();
    while (b < e && IsSpaceW(s[b])) ++b;
    while (e > b && IsSpaceW(s[e - 1])) --e;
    return s.substr(b, e - b);
}

std::string TrimA(const std::string& s) {
    size_t b = 0, e = s.size();
    auto sp = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; };
    while (b < e && sp(s[b])) ++b;
    while (e > b && sp(s[e - 1])) --e;
    return s.substr(b, e - b);
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string Base64Encode(const void* data, size_t size) {
    static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char* p = static_cast<const unsigned char*>(data);
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    size_t i = 0;
    while (i + 3 <= size) {
        unsigned v = (p[i] << 16) | (p[i + 1] << 8) | p[i + 2];
        out.push_back(kTable[(v >> 18) & 63]);
        out.push_back(kTable[(v >> 12) & 63]);
        out.push_back(kTable[(v >> 6) & 63]);
        out.push_back(kTable[v & 63]);
        i += 3;
    }
    if (size - i == 1) {
        unsigned v = p[i] << 16;
        out.push_back(kTable[(v >> 18) & 63]);
        out.push_back(kTable[(v >> 12) & 63]);
        out += "==";
    } else if (size - i == 2) {
        unsigned v = (p[i] << 16) | (p[i + 1] << 8);
        out.push_back(kTable[(v >> 18) & 63]);
        out.push_back(kTable[(v >> 12) & 63]);
        out.push_back(kTable[(v >> 6) & 63]);
        out.push_back('=');
    }
    return out;
}

namespace {

std::string HashHex(LPCWSTR algorithm, const void* data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string result;
    if (BCryptOpenAlgorithmProvider(&alg, algorithm, nullptr, 0) != 0) {
        throw PluginError(kInternal, L"无法初始化哈希算法。");
    }
    DWORD objLen = 0, hashLen = 0, cb = 0;
    BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cb, 0);
    BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cb, 0);
    std::vector<UCHAR> obj(objLen), digest(hashLen);
    bool ok = BCryptCreateHash(alg, &hash, obj.data(), objLen, nullptr, 0, 0) == 0;
    const UCHAR* p = static_cast<const UCHAR*>(data);
    size_t remaining = size;
    while (ok && remaining > 0) {
        ULONG chunk = remaining > 0x40000000u ? 0x40000000u : static_cast<ULONG>(remaining);
        ok = BCryptHashData(hash, const_cast<PUCHAR>(p), chunk, 0) == 0;
        p += chunk;
        remaining -= chunk;
    }
    if (ok) ok = BCryptFinishHash(hash, digest.data(), hashLen, 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) throw PluginError(kInternal, L"计算哈希失败。");
    static const char kHex[] = "0123456789abcdef";
    for (UCHAR b : digest) {
        result.push_back(kHex[b >> 4]);
        result.push_back(kHex[b & 15]);
    }
    return result;
}

}  // namespace

std::string Sha1Hex(const void* data, size_t size) { return HashHex(BCRYPT_SHA1_ALGORITHM, data, size); }
std::string Sha256Hex(const void* data, size_t size) { return HashHex(BCRYPT_SHA256_ALGORITHM, data, size); }

std::string NewUuid() {
    UUID u;
    if (UuidCreate(&u) == RPC_S_UUID_NO_ADDRESS) {
        throw PluginError(kInternal, L"无法生成设备标识。");
    }
    char buf[40];
    wsprintfA(buf, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
              u.Data1, u.Data2, u.Data3, u.Data4[0], u.Data4[1], u.Data4[2], u.Data4[3],
              u.Data4[4], u.Data4[5], u.Data4[6], u.Data4[7]);
    return buf;
}

bool IsUuid(const std::string& s) {
    if (s.size() != 36) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return false;
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

void DebugLog(const std::wstring& message) {
    OutputDebugStringW((L"[BoyRecog] " + message + L"\n").c_str());
}

}  // namespace boy
