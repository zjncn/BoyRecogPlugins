#include "baimiao.h"

#include <chrono>
#include <mutex>
#include <optional>
#include <regex>
#include <thread>
#include <vector>

#include "baimiao_result.h"
#include "http.h"
#include "store.h"

using nlohmann::json;

namespace boy::baimiao {

namespace {

const char kBaseUrl[] = "https://web.baimiaoapp.com";
const char kUserAgent[] =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 "
    "Safari/537.36";
const wchar_t kUserAgentW[] =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 "
    L"Safari/537.36";
const wchar_t kSessionFile[] = L"session.dat";
const wchar_t kEntropy[] = L"BoyRecogBaimiao.session.v1";

constexpr int kConnectTimeoutMs = 10000;
constexpr int kRequestTimeoutMs = 30000;
constexpr int kUploadTimeoutMs = 60000;
constexpr double kPollIntervalSeconds = 0.5;
constexpr double kMaxPollIntervalSeconds = 2.0;
constexpr int kMaxPollSeconds = 120;
constexpr int kDeviceLimitErrorCode = 400401;
constexpr int kRequestAttempts = 3;

std::recursive_mutex g_sessionMutex;

std::string DumpJson(const json& j) {
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool IsTruthy(const json& j) {
    if (j.is_null()) return false;
    if (j.is_boolean()) return j.get<bool>();
    if (j.is_number_integer()) return j.get<int64_t>() != 0;
    if (j.is_number_float()) return j.get<double>() != 0.0;
    if (j.is_string()) return !j.get_ref<const std::string&>().empty();
    if (j.is_array() || j.is_object()) return !j.empty();
    return true;
}

std::string TextOf(const json& v) {
    if (v.is_string()) return v.get<std::string>();
    return DumpJson(v);
}

const json* Get(const json& obj, const char* key) {
    if (!obj.is_object()) return nullptr;
    auto it = obj.find(key);
    return it == obj.end() ? nullptr : &*it;
}

// ------------------------------------------------------------------ 会话存储

struct Session {
    std::string uuid;
    std::string token;
    std::wstring accountLabel;
    int vip = -1;

    bool operator==(const Session& o) const {
        return uuid == o.uuid && token == o.token && accountLabel == o.accountLabel && vip == o.vip;
    }
};

std::optional<Session> LoadSession() {
    std::string plain;
    if (!ReadProtectedFile(kSessionFile, kEntropy, &plain)) return std::nullopt;
    json j = json::parse(plain, nullptr, false);
    if (!j.is_object()) return std::nullopt;
    const json* uuid = Get(j, "uuid");
    const json* token = Get(j, "token");
    if (!uuid || !uuid->is_string() || !IsUuid(uuid->get<std::string>()) || !token || !token->is_string()) {
        return std::nullopt;
    }
    Session s;
    s.uuid = ToLowerAscii(uuid->get<std::string>());
    s.token = token->get<std::string>();
    const json* label = Get(j, "accountLabel");
    if (label && label->is_string()) s.accountLabel = Utf8ToWide(label->get<std::string>());
    const json* vip = Get(j, "vip");
    if (vip && vip->is_number_integer()) {
        int64_t v = vip->get<int64_t>();
        if (v >= 0 && v <= 3) s.vip = static_cast<int>(v);
    }
    return s;
}

std::wstring CollapseSpaces(const std::wstring& s) {
    std::wstring out;
    bool pending = false;
    for (wchar_t c : s) {
        if (IsSpaceW(c)) {
            pending = !out.empty();
        } else {
            if (pending) out += L' ';
            pending = false;
            out += c;
        }
    }
    return out;
}

// 账号摘要：昵称，其次脱敏手机号/邮箱，最后是用户 ID。
void FillUserSummary(const json& user, Session* session) {
    session->accountLabel.clear();
    session->vip = -1;
    if (!user.is_object()) return;
    for (const char* field : {"nickname", "mobile", "email"}) {
        const json* v = Get(user, field);
        if (!v || !v->is_string()) continue;
        std::wstring value = CollapseSpaces(Utf8ToWide(v->get<std::string>()));
        if (value.empty()) continue;
        std::string name = field;
        if (name == "mobile" && value.size() > 7) {
            value = value.substr(0, 3) + L"****" + value.substr(value.size() - 4);
        } else if (name == "email") {
            size_t at = value.find(L'@');
            if (at != std::wstring::npos && at + 1 < value.size()) {
                value = value.substr(0, std::min<size_t>(at, 1)) + L"***" + value.substr(at);
            }
        }
        session->accountLabel = value;
        break;
    }
    if (session->accountLabel.empty()) {
        const json* id = Get(user, "id");
        if (id && (id->is_number_integer() || id->is_string())) {
            std::wstring text = TrimW(Utf8ToWide(TextOf(*id)));
            if (!text.empty()) session->accountLabel = L"#" + text;
        }
    }
    const json* vip = Get(user, "vip");
    if (vip && vip->is_number_integer()) {
        int64_t v = vip->get<int64_t>();
        if (v >= 0 && v <= 3) session->vip = static_cast<int>(v);
    }
}

void SaveSession(const Session& s) {
    json j = {{"uuid", s.uuid}, {"token", s.token}};
    if (!s.accountLabel.empty()) j["accountLabel"] = WideToUtf8(s.accountLabel);
    if (s.vip >= 0) j["vip"] = s.vip;
    WriteProtectedFile(kSessionFile, kEntropy, DumpJson(j));
}

// 仅当存储的令牌仍是 expectedToken 时才替换，避免覆盖并发登录/退出的结果。
bool ReplaceStoredLoginToken(const std::string& uuid, const std::string& expectedToken,
                             const std::string& newToken, const json& user) {
    std::lock_guard<std::recursive_mutex> lock(g_sessionMutex);
    std::optional<Session> session = LoadSession();
    if (!session || session->uuid != uuid || session->token != expectedToken) return false;
    Session updated;
    updated.uuid = uuid;
    updated.token = newToken;
    FillUserSummary(user, &updated);
    if (*session == updated) return true;
    SaveSession(updated);
    return true;
}

std::string GetOrCreateDeviceUuid() {
    std::lock_guard<std::recursive_mutex> lock(g_sessionMutex);
    std::optional<Session> session = LoadSession();
    if (session) return session->uuid;
    Session fresh;
    fresh.uuid = NewUuid();
    // 登录前先保存，登录失败后不会为同一台电脑反复注册新设备。
    SaveSession(fresh);
    return fresh.uuid;
}

// ------------------------------------------------------------------ Web 客户端

// WinHTTP 会话句柄创建时会做一次代理自动检测（WPAD），这一步在没有配置代理的网络上也要走完
// 整套发现流程，比较慢；但同一个会话句柄内发出的后续请求不会重复检测。每次识别都新建一个
// HttpSession 就等于每次都重新测一次代理，是识别变慢的主要原因。这里用进程内共享的单例，
// 代理检测只在本插件被读屏加载后第一次识别时做一次。
HttpSession& SharedSession() {
    static HttpSession session(kUserAgentW, false);
    return session;
}

class WebClient {
public:
    WebClient(std::string deviceUuid, std::string loginToken)
        : uuid_(std::move(deviceUuid)), token_(std::move(loginToken)), session_(SharedSession()) {}

    static WebClient FromStoredLogin() {
        std::optional<Session> session;
        {
            std::lock_guard<std::recursive_mutex> lock(g_sessionMutex);
            session = LoadSession();
        }
        if (!session || session->token.empty()) {
            throw PluginError(kAuth, L"请先在白描引擎设置中登录白描账号。");
        }
        return WebClient(session->uuid, session->token);
    }

    // 以 code==1 为成功，返回 data 对象；其余按白描的错误约定抛出。
    json RequestData(const std::string& method, const std::string& path,
                     const std::vector<std::pair<std::string, std::string>>& params, const json* payload,
                     bool authenticationRequest, bool retry) {
        HttpRequest req;
        req.method = method;
        req.url = std::string(kBaseUrl) + path;
        if (!params.empty()) req.url += "?" + BuildQuery(params);
        req.headers = {{"Accept", "application/json, text/plain, */*"},
                       {"Origin", kBaseUrl},
                       {"Referer", std::string(kBaseUrl) + "/"},
                       {"User-Agent", kUserAgent},
                       {"X-Auth-Token", token_},
                       {"X-Auth-Uuid", uuid_}};
        if (payload) {
            req.body = DumpJson(*payload);
            req.contentType = "application/json";
        }
        req.connectTimeoutMs = kConnectTimeoutMs;
        req.receiveTimeoutMs = kRequestTimeoutMs;
        req.followRedirects = false;

        HttpResponse response = SendWithRetry(req, retry);
        ThrowForHttpStatus(response);

        json body = json::parse(response.body, nullptr, false);
        if (!body.is_object()) throw PluginError(kApi, L"白描返回了无效的接口数据。");
        const json* code = Get(body, "code");
        if (!(code && code->is_number() && code->get<double>() == 1.0)) {
            ThrowApiError(body, authenticationRequest);
        }
        const json* data = Get(body, "data");
        if (!data || !data->is_object()) throw PluginError(kApi, L"白描返回了无效的接口数据。");
        return *data;
    }

    void RefreshLogin() {
        std::string expected = token_;
        json empty = json::object();
        json data;
        try {
            data = RequestData("POST", "/api/user/login/anonymous", {}, &empty, false, false);
        } catch (const PluginError& e) {
            bool expired = e.code() == kAuth || (e.code() == kApi && e.hasServiceCode() && e.serviceCode() == 4);
            if (!expired) throw;
            token_.clear();
            ReplaceStoredLoginToken(uuid_, expected, "", json());
            if (e.code() == kAuth) throw;
            throw PluginError(kAuth, L"白描登录已过期，请重新登录。", e.serviceCode());
        }
        const json* token = Get(data, "token");
        const json* user = Get(data, "user");
        if (!token || !token->is_string() || token->get<std::string>().empty() || !user || !user->is_object() ||
            user->empty()) {
            token_.clear();
            ReplaceStoredLoginToken(uuid_, expected, "", json());
            throw PluginError(kAuth, L"白描登录已过期，请重新登录。");
        }
        std::string newToken = token->get<std::string>();
        bool changed = newToken != expected;
        token_ = newToken;
        try {
            ReplaceStoredLoginToken(uuid_, expected, newToken, *user);
        } catch (const PluginError&) {
            if (changed) throw;  // 令牌已轮换却没存下来，下次会失效，必须报告
            // 仅账号摘要没更新，不影响识别。
        }
    }

    json Recognize(const void* png, size_t size, bool formula) {
        if (!png || size == 0) throw PluginError(kInvalidArg, L"没有可识别的图片。");
        const std::string type = formula ? "latex" : "image";
        RefreshLogin();

        json permissionRequest = {{"mode", "single"}, {"version", "v2"}};
        if (formula) permissionRequest["type"] = "latex";
        json permission = RequestData("POST", "/api/perm/single", {}, &permissionRequest, false, false);
        const json* engineField = Get(permission, "engine");
        const json* permToken = Get(permission, "token");
        static const std::regex kEnginePattern("^[A-Za-z0-9_-]+$");
        if (!engineField || !engineField->is_string() ||
            !std::regex_match(engineField->get<std::string>(), kEnginePattern) || !permToken ||
            !permToken->is_string() || permToken->get<std::string>().empty()) {
            throw PluginError(kApi, L"白描没有授予可用的识别权限。");
        }
        const std::string engine = engineField->get<std::string>();

        json signData = RequestData("GET", "/api/oss/sign", {{"mime_type", "image/png"}}, nullptr, false, true);
        const json* result = Get(signData, "result");
        json sign = result ? *result : signData;
        static const char* const kSignFields[] = {"host",        "file_key",         "policy",        "signature",
                                                  "x_oss_credential", "x_oss_date", "security_token"};
        for (const char* field : kSignFields) {
            const json* v = Get(sign, field);
            if (!v || !v->is_string() || v->get<std::string>().empty()) {
                throw PluginError(kApi, L"白描返回了无效的图片上传签名。");
            }
        }
        UploadImage(sign, png, size);

        std::string dataUri = "data:image/png;base64," + Base64Encode(png, size);
        std::string hash = Sha1Hex(dataUri.data(), dataUri.size());
        json startRequest = {{"batchId", ""},
                             {"total", 1},
                             {"token", permToken->get<std::string>()},
                             {"hash", hash},
                             {"fileKey", sign["file_key"]}};
        json start = RequestData("POST", "/api/ocr/" + type + "/" + engine, {}, &startRequest, false, false);
        const json* jobId = Get(start, "jobStatusId");
        if (!jobId || !jobId->is_string() || jobId->get<std::string>().empty()) {
            throw PluginError(kApi, L"白描没有启动识别任务。");
        }
        return WaitForResult(engine, jobId->get<std::string>(), type);
    }

    void ServerLogout() {
        json empty = json::object();
        RequestData("POST", "/api/user/logout", {}, &empty, false, false);
    }

private:
    HttpResponse SendWithRetry(const HttpRequest& req, bool retry) {
        int attempts = retry ? kRequestAttempts : 1;
        double delay = 0.5;
        for (int attempt = 1;; ++attempt) {
            try {
                HttpResponse response = session_.Send(req);
                bool transient = response.status == 429 || response.status >= 500;
                if (!transient || attempt >= attempts) return response;
            } catch (const PluginError& e) {
                if ((e.code() != kNetwork && e.code() != kTimeout) || attempt >= attempts) throw;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(delay * 1000)));
            delay *= 1.5;
        }
    }

    [[noreturn]] void ThrowApiError(const json& payload, bool authenticationRequest) {
        const json* msg = Get(payload, "msg");
        const json* message = Get(payload, "message");
        const json* data = Get(payload, "data");
        const json* respCodeField = data ? Get(*data, "respCode") : nullptr;
        const json* codeField = Get(payload, "code");

        std::wstring text;
        std::string messageText;
        if (msg && IsTruthy(*msg)) {
            messageText = TextOf(*msg);
        } else if (message && IsTruthy(*message)) {
            messageText = TextOf(*message);
        }
        if (!messageText.empty()) {
            text = Utf8ToWide(messageText);
            if (respCodeField && !respCodeField->is_null()) text += L" (" + Utf8ToWide(TextOf(*respCodeField)) + L")";
        } else if (respCodeField && !respCodeField->is_null()) {
            text = L"白描返回了服务错误码 " + Utf8ToWide(TextOf(*respCodeField)) + L"。";
        } else if (codeField && !codeField->is_null()) {
            text = L"白描返回了接口错误码 " + Utf8ToWide(TextOf(*codeField)) + L"。";
        } else {
            text = L"白描返回了未知的接口错误。";
        }

        bool hasCode = false;
        int errorCode = 0;
        if (codeField && codeField->is_number_integer()) {
            hasCode = true;
            errorCode = codeField->get<int>();
        }
        if (errorCode != 4 && respCodeField && respCodeField->is_number_integer()) {
            hasCode = true;
            errorCode = respCodeField->get<int>();
        }

        if (authenticationRequest) {
            std::wstring loginMessage = L"白描登录失败：" + text;
            if (hasCode && errorCode == kDeviceLimitErrorCode) {
                loginMessage += L"\n\n请先在白描手机 App 中退出不再使用的设备，然后重试。";
            }
            if (hasCode) throw PluginError(kAuth, loginMessage, errorCode);
            throw PluginError(kAuth, loginMessage);
        }
        if (hasCode) throw PluginError(kApi, L"白描接口错误：" + text, errorCode);
        throw PluginError(kApi, L"白描接口错误：" + text);
    }

    void UploadImage(const json& sign, const void* png, size_t size) {
        std::string host = sign["host"].get<std::string>();
        size_t hostEnd = host.find_first_of("/?#", 8);
        std::string authority = host.size() > 8 ? host.substr(8, hostEnd == std::string::npos ? std::string::npos : hostEnd - 8) : "";
        if (host.rfind("https://", 0) != 0 || authority.empty() || authority.find('@') != std::string::npos) {
            throw PluginError(kApi, L"白描返回了无效的图片上传地址。");
        }
        MultipartBody form;
        form.AddField("success_action_status", "200");
        form.AddField("policy", sign["policy"].get<std::string>());
        form.AddField("x-oss-signature", sign["signature"].get<std::string>());
        form.AddField("x-oss-signature-version", "OSS4-HMAC-SHA256");
        form.AddField("x-oss-credential", sign["x_oss_credential"].get<std::string>());
        form.AddField("x-oss-date", sign["x_oss_date"].get<std::string>());
        form.AddField("key", sign["file_key"].get<std::string>());
        form.AddField("x-oss-security-token", sign["security_token"].get<std::string>());
        form.AddFile("file", "image.png", "image/png", png, size);

        HttpRequest req;
        req.method = "POST";
        req.url = host;
        req.headers = {{"User-Agent", "BoyRecog"}};
        req.contentType = form.ContentType();
        req.body = form.Finish();
        req.followRedirects = false;
        req.connectTimeoutMs = kConnectTimeoutMs;
        req.sendTimeoutMs = kUploadTimeoutMs;
        req.receiveTimeoutMs = kUploadTimeoutMs;
        HttpResponse response = session_.Send(req);
        ThrowForHttpStatus(response);
    }

    static void RaiseTaskError(const json& result) {
        auto isZero = [](const json* v) {
            if (!v || v->is_null()) return true;
            if (v->is_number()) return v->get<double>() == 0.0;
            if (v->is_string()) return v->get<std::string>() == "0";
            return false;
        };
        auto pickMessage = [&](std::initializer_list<const char*> names) {
            for (const char* name : names) {
                const json* v = Get(result, name);
                if (v && IsTruthy(*v)) return Utf8ToWide(TextOf(*v));
            }
            return std::wstring(L"白描 OCR 任务失败。");
        };
        const json* errorCode = Get(result, "errorCode");
        if (isZero(errorCode)) errorCode = Get(result, "error_code");
        if (!isZero(errorCode)) {
            std::wstring text = pickMessage({"errorMsg", "error_msg", "message"});
            if (errorCode->is_number_integer()) throw PluginError(kApi, text, errorCode->get<int>());
            throw PluginError(kApi, text);
        }
        const json* isSuccess = Get(result, "isSuccess");
        if (isSuccess && isSuccess->is_boolean() && !isSuccess->get<bool>()) {
            throw PluginError(kApi, L"白描 OCR 任务失败。");
        }
        const json* sid = Get(result, "sid");
        const json* code = Get(result, "code");
        if (sid && !sid->is_null() && code && !code->is_null()) {
            bool okCode = (code->is_number() && (code->get<double>() == 0.0 || code->get<double>() == 1.0)) ||
                          (code->is_string() && (code->get<std::string>() == "0" || code->get<std::string>() == "1"));
            if (!okCode) throw PluginError(kApi, pickMessage({"msg", "message"}));
        }
    }

    json WaitForResult(const std::string& engine, const std::string& jobStatusId, const std::string& type) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kMaxPollSeconds);
        double interval = kPollIntervalSeconds;
        bool first = true;
        while (std::chrono::steady_clock::now() < deadline) {
            if (!first) {
                std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(interval * 1000)));
                interval = std::min(interval * 2, kMaxPollIntervalSeconds);
            }
            first = false;
            json data = RequestData("GET", "/api/ocr/" + type + "/" + engine + "/status",
                                    {{"jobStatusId", jobStatusId}}, nullptr, false, true);
            const json* isEnded = Get(data, "isEnded");
            if (isEnded && isEnded->is_boolean() && !isEnded->get<bool>()) continue;
            if (!isEnded || !isEnded->is_boolean()) throw PluginError(kApi, L"白描返回了无效的识别任务状态。");
            const json* resp = Get(data, "ydResp");
            if (!resp || !resp->is_object()) throw PluginError(kApi, L"白描返回了无效的识别结果。");
            RaiseTaskError(*resp);
            return type == "latex" ? NormalizeFormulaResult(engine, *resp) : NormalizeOcrResult(engine, *resp);
        }
        throw PluginError(kTimeout, L"白描识别超时。");
    }

    std::string uuid_;
    std::string token_;
    HttpSession& session_;
};

}  // namespace

// ---------------------------------------------------------------- 公共接口

bool HasStoredLogin() {
    std::lock_guard<std::recursive_mutex> lock(g_sessionMutex);
    try {
        std::optional<Session> s = LoadSession();
        return s && !s->token.empty();
    } catch (const PluginError&) {
        return false;
    }
}

bool GetStoredAccount(std::wstring* label, int* vip) {
    std::lock_guard<std::recursive_mutex> lock(g_sessionMutex);
    try {
        std::optional<Session> s = LoadSession();
        if (!s || s->token.empty()) return false;
        *label = s->accountLabel;
        *vip = s->vip;
        return true;
    } catch (const PluginError&) {
        return false;
    }
}

std::wstring MembershipName(int vip) {
    switch (vip) {
    case 0: return L"普通用户";
    case 1: return L"普通会员";
    case 2: return L"黄金会员";
    case 3: return L"超级会员";
    }
    return L"";
}

void Login(const std::wstring& account, const std::wstring& password) {
    std::wstring name = TrimW(account);
    if (name.empty() || password.empty()) {
        throw PluginError(kAuth, L"请输入白描账号（邮箱或手机号）和密码。");
    }
    std::string uuid = GetOrCreateDeviceUuid();
    WebClient client(uuid, "");
    bool allDigits = true;
    for (wchar_t c : name) {
        if (c < L'0' || c > L'9') {
            allDigits = false;
            break;
        }
    }
    json payload = {{"username", WideToUtf8(name)},
                    {"password", WideToUtf8(password)},
                    {"type", allDigits ? "mobile" : "email"}};
    json data = client.RequestData("POST", "/api/user/login", {}, &payload, true, false);
    const json* token = Get(data, "token");
    if (!token || !token->is_string() || token->get<std::string>().empty()) {
        throw PluginError(kAuth, L"白描返回了无效的登录信息。");
    }
    Session session;
    session.uuid = uuid;
    session.token = token->get<std::string>();
    const json* user = Get(data, "user");
    FillUserSummary(user ? *user : json(), &session);
    std::lock_guard<std::recursive_mutex> lock(g_sessionMutex);
    SaveSession(session);
}

void Logout() {
    std::optional<Session> session;
    {
        std::lock_guard<std::recursive_mutex> lock(g_sessionMutex);
        session = LoadSession();
        if (!session) return;
        Session cleared;
        cleared.uuid = session->uuid;  // 保留设备标识，避免重复注册新设备
        SaveSession(cleared);
    }
    if (session->token.empty()) return;
    try {
        WebClient(session->uuid, session->token).ServerLogout();
    } catch (const PluginError& e) {
        DebugLog(L"白描服务端注销失败（本地登录已清除）：" + e.message());
    }
}

json RecognizeImage(const void* png, size_t size) {
    return WebClient::FromStoredLogin().Recognize(png, size, false);
}

json RecognizeFormula(const void* png, size_t size) {
    return WebClient::FromStoredLogin().Recognize(png, size, true);
}

}  // namespace boy::baimiao
