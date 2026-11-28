#include "http.h"

#include <windows.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

namespace boy {

namespace {

constexpr size_t kMaxResponseBytes = 64u * 1024u * 1024u;

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif
#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_ALL
#define WINHTTP_DECOMPRESSION_FLAG_ALL 0x00000003
#endif
constexpr DWORD kTls12 = 0x00000800;
constexpr DWORD kTls13 = 0x00002000;

[[noreturn]] void ThrowWinHttpError(DWORD error, const AbortToken* token) {
    if (token && token->IsAborted()) {
        throw PluginError(kCancelled, L"请求已取消。");
    }
    if (error == ERROR_WINHTTP_TIMEOUT) {
        throw PluginError(kTimeout, L"网络请求超时，请稍后重试。");
    }
    if (error == ERROR_WINHTTP_OPERATION_CANCELLED) {
        throw PluginError(kCancelled, L"请求已取消。");
    }
    throw PluginError(kNetwork,
                      L"网络连接失败，请检查网络后重试。（错误码 " + std::to_wstring(error) + L"）");
}

struct HandleCloser {
    HINTERNET h;
    explicit HandleCloser(HINTERNET handle) : h(handle) {}
    ~HandleCloser() {
        if (h) WinHttpCloseHandle(h);
    }
    HandleCloser(const HandleCloser&) = delete;
    HandleCloser& operator=(const HandleCloser&) = delete;
};

}  // namespace

// ---------------------------------------------------------------- AbortToken

void AbortToken::Abort() {
    std::lock_guard<std::mutex> lock(mutex_);
    aborted_ = true;
    if (handle_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(handle_));
        handle_ = nullptr;
    }
}

bool AbortToken::Attach(void* requestHandle) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (aborted_) return false;
    handle_ = requestHandle;
    return true;
}

void AbortToken::Detach() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (handle_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(handle_));
        handle_ = nullptr;
    }
}

// --------------------------------------------------------------- HttpSession

HttpSession::HttpSession(const std::wstring& userAgent, bool enableCookies) : cookies_(enableCookies) {
    HINTERNET h = WinHttpOpen(userAgent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h) {
        // 旧系统不支持自动代理，退回系统默认代理配置。
        h = WinHttpOpen(userAgent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!h) {
        throw PluginError(kNetwork, L"无法初始化网络组件。");
    }
    // 优先启用 TLS 1.2/1.3；不支持 1.3 的系统退回仅 1.2。
    DWORD protocols = kTls12 | kTls13;
    if (!WinHttpSetOption(h, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
        protocols = kTls12;
        WinHttpSetOption(h, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
    }
    DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(h, WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof(decompression));
    handle_ = h;
}

HttpSession::~HttpSession() {
    if (handle_) WinHttpCloseHandle(static_cast<HINTERNET>(handle_));
}

HttpResponse HttpSession::Send(const HttpRequest& req) {
    AbortToken localToken;
    AbortToken* token = req.abortToken ? req.abortToken : &localToken;
    if (token->IsAborted()) throw PluginError(kCancelled, L"请求已取消。");

    std::wstring url = Utf8ToWide(req.url);
    URL_COMPONENTS uc = {};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc) || !uc.lpszHostName) {
        throw PluginError(kInvalidArg, L"无效的请求地址。");
    }
    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring object;
    if (uc.lpszUrlPath && uc.dwUrlPathLength) object.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength) object.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (object.empty()) object = L"/";

    HandleCloser connect(WinHttpConnect(static_cast<HINTERNET>(handle_), host.c_str(), uc.nPort, 0));
    if (!connect.h) ThrowWinHttpError(GetLastError(), token);

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    std::wstring method = Utf8ToWide(req.method);
    HINTERNET request = WinHttpOpenRequest(connect.h, method.c_str(), object.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) ThrowWinHttpError(GetLastError(), token);
    if (!token->Attach(request)) {
        WinHttpCloseHandle(request);
        throw PluginError(kCancelled, L"请求已取消。");
    }
    // 无论成功还是异常，都由令牌关闭请求句柄（顺序：先请求后连接）。
    struct Guard {
        AbortToken* t;
        ~Guard() { t->Detach(); }
    } guard{token};

    DWORD redirectPolicy = req.followRedirects ? WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP
                                               : WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));
    if (!cookies_) {
        DWORD disable = WINHTTP_DISABLE_COOKIES;
        WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
    }
    WinHttpSetTimeouts(request, 10000, req.connectTimeoutMs, req.sendTimeoutMs, req.receiveTimeoutMs);

    // 逐个添加请求头。REPLACE 用来覆盖会话默认的 User-Agent；但值为空时 REPLACE 的含义是“删除该头”，
    // 会得到 ERROR_WINHTTP_HEADER_NOT_FOUND，所以空值请求头只用 ADD（失败则忽略，等价于不发送）。
    auto addHeader = [&](const std::string& name, const std::string& value) {
        std::wstring line = Utf8ToWide(name) + L": " + Utf8ToWide(value) + L"\r\n";
        DWORD flags = WINHTTP_ADDREQ_FLAG_ADD | (value.empty() ? 0 : WINHTTP_ADDREQ_FLAG_REPLACE);
        if (!WinHttpAddRequestHeaders(request, line.c_str(), static_cast<DWORD>(-1), flags) && !value.empty()) {
            ThrowWinHttpError(GetLastError(), token);
        }
    };
    for (const auto& h : req.headers) addHeader(h.first, h.second);
    if (!req.contentType.empty()) addHeader("Content-Type", req.contentType);

    const void* bodyData = req.body.empty() ? WINHTTP_NO_REQUEST_DATA : req.body.data();
    DWORD bodySize = static_cast<DWORD>(req.body.size());
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, const_cast<void*>(bodyData),
                            bodySize, bodySize, 0)) {
        ThrowWinHttpError(GetLastError(), token);
    }
    if (!WinHttpReceiveResponse(request, nullptr)) {
        ThrowWinHttpError(GetLastError(), token);
    }

    HttpResponse response;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) {
        ThrowWinHttpError(GetLastError(), token);
    }
    response.status = static_cast<int>(status);

    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) ThrowWinHttpError(GetLastError(), token);
        if (available == 0) break;
        if (response.body.size() + available > kMaxResponseBytes) {
            throw PluginError(kApi, L"服务返回的数据过大。");
        }
        size_t old = response.body.size();
        response.body.resize(old + available);
        DWORD read = 0;
        if (!WinHttpReadData(request, &response.body[old], available, &read)) {
            ThrowWinHttpError(GetLastError(), token);
        }
        response.body.resize(old + read);
        if (read == 0) break;
    }
    return response;
}

// ------------------------------------------------------------------- helpers

std::string UrlEncode(const std::string& s) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '.' || c == '_' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    return out;
}

std::string BuildQuery(const std::vector<std::pair<std::string, std::string>>& params) {
    std::string out;
    for (const auto& p : params) {
        if (!out.empty()) out.push_back('&');
        out += UrlEncode(p.first) + "=" + UrlEncode(p.second);
    }
    return out;
}

MultipartBody::MultipartBody() {
    static std::atomic<unsigned> counter{0};
    char buf[64];
    wsprintfA(buf, "----BoyRecogFormBoundary%08lx%08lx", static_cast<unsigned long>(GetTickCount()),
              static_cast<unsigned long>(++counter));
    boundary_ = buf;
}

void MultipartBody::AddField(const std::string& name, const std::string& value) {
    body_ += "--" + boundary_ + "\r\n";
    body_ += "Content-Disposition: form-data; name=\"" + name + "\"\r\n\r\n";
    body_ += value;
    body_ += "\r\n";
}

void MultipartBody::AddFile(const std::string& name, const std::string& fileName,
                            const std::string& contentType, const void* data, size_t size) {
    body_ += "--" + boundary_ + "\r\n";
    body_ += "Content-Disposition: form-data; name=\"" + name + "\"; filename=\"" + fileName + "\"\r\n";
    body_ += "Content-Type: " + contentType + "\r\n\r\n";
    body_.append(static_cast<const char*>(data), size);
    body_ += "\r\n";
}

std::string MultipartBody::Finish() {
    body_ += "--" + boundary_ + "--\r\n";
    return std::move(body_);
}

std::wstring HttpErrorDetails(const HttpResponse& response) {
    try {
        nlohmann::json j = nlohmann::json::parse(response.body);
        if (j.is_object()) {
            auto err = j.find("error");
            if (err != j.end()) {
                if (err->is_object()) {
                    auto m = err->find("message");
                    if (m != err->end() && m->is_string() && !m->get<std::string>().empty()) {
                        return Utf8ToWide(m->get<std::string>());
                    }
                } else if (err->is_string() && !err->get<std::string>().empty()) {
                    return Utf8ToWide(err->get<std::string>());
                }
            }
            auto m = j.find("message");
            if (m != j.end() && m->is_string() && !m->get<std::string>().empty()) {
                return Utf8ToWide(m->get<std::string>());
            }
        }
    } catch (...) {
    }
    std::wstring text = TrimW(Utf8ToWide(response.body));
    if (text.size() > 200) text.resize(200);
    return text;
}

void ThrowForHttpStatus(const HttpResponse& response) {
    if (response.status < 400) return;
    int code = response.status;
    if (code == 401 || code == 403) {
        throw PluginError(kAuth, L"身份验证失败，请检查账号或凭据。（HTTP " + std::to_wstring(code) + L"）", code);
    }
    std::wstring details = HttpErrorDetails(response);
    if (details.empty() && (code == 429 || code >= 500)) {
        throw PluginError(kApi,
                          L"服务暂时不可用或请求过于频繁（HTTP " + std::to_wstring(code) + L"），请稍后重试。", code);
    }
    if (details.empty()) details = L"服务未提供更多信息。";
    throw PluginError(kApi, L"服务返回错误：HTTP " + std::to_wstring(code) + L"。详情：" + details, code);
}

}  // namespace boy
