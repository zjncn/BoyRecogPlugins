// 基于 WinHTTP 的同步 HTTP 客户端（无第三方依赖，自动使用系统代理）。
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "util.h"

namespace boy {

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

// 线程安全的请求中止令牌：另一个线程调用 Abort() 会让正在进行的 Send() 立即失败。
class AbortToken {
public:
    void Abort();
    bool IsAborted() const { return aborted_.load(); }

private:
    friend class HttpSession;
    bool Attach(void* requestHandle);  // 已中止则返回 false
    void Detach();                     // 关闭仍归令牌所有的句柄

    std::mutex mutex_;
    void* handle_ = nullptr;
    std::atomic<bool> aborted_{false};
};

struct HttpRequest {
    std::string method = "GET";
    std::string url;  // 绝对地址（UTF-8，已做百分号编码）
    HttpHeaders headers;
    std::string body;
    std::string contentType;  // 非空时自动添加 Content-Type
    int connectTimeoutMs = 10000;
    int sendTimeoutMs = 30000;
    int receiveTimeoutMs = 30000;
    bool followRedirects = true;
    AbortToken* abortToken = nullptr;
};

struct HttpResponse {
    int status = 0;
    std::string body;
};

class HttpSession {
public:
    // enableCookies=false 时每个请求都禁用 Cookie（等价于不带会话的 requests.request）。
    HttpSession(const std::wstring& userAgent, bool enableCookies);
    ~HttpSession();
    HttpSession(const HttpSession&) = delete;
    HttpSession& operator=(const HttpSession&) = delete;

    // 网络层错误抛出 PluginError(kNetwork/kTimeout/kCancelled)；HTTP 状态码由调用方判断。
    HttpResponse Send(const HttpRequest& request);

private:
    void* handle_ = nullptr;
    bool cookies_;
};

std::string UrlEncode(const std::string& s);
std::string BuildQuery(const std::vector<std::pair<std::string, std::string>>& params);

// 构造 multipart/form-data 请求体。
class MultipartBody {
public:
    MultipartBody();
    void AddField(const std::string& name, const std::string& value);
    void AddFile(const std::string& name, const std::string& fileName,
                 const std::string& contentType, const void* data, size_t size);
    // 追加结束分隔符并返回完整请求体（只能调用一次）。
    std::string Finish();
    std::string ContentType() const { return "multipart/form-data; boundary=" + boundary_; }

private:
    std::string boundary_;
    std::string body_;
};

// 从错误响应中提取简短的可读详情（对应 visAware 的 _getHttpErrorDetails）。
std::wstring HttpErrorDetails(const HttpResponse& response);

// 4xx/5xx 时抛出带中文说明的 PluginError；其余状态码直接返回。
void ThrowForHttpStatus(const HttpResponse& response);

}  // namespace boy
