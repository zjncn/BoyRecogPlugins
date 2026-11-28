#include "bemyeyes.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "http.h"
#include "image.h"
#include "store.h"

using nlohmann::json;

namespace boy::bemyeyes {

namespace {

const char kAppSecret[] = "55519e815ff7b09ab971de5564baa282eca53af1eb528385fb98a34f2010e8c7";
const char kUserAgent[] = "okhttp/3.14.9";
const wchar_t kUserAgentW[] = L"okhttp/3.14.9";
const char kApiBase[] = "https://api.bemyeyes.com/api/v2/";
const char kGatewayBase[] = "https://gateway.bemyeyes.com/api/v2/";
constexpr int kRequestTimeoutMs = 30000;
constexpr int kPollTimeoutMs = 40000;
constexpr int kDescriptionTimeoutSeconds = 120;
constexpr int kGatewayAuthTimeoutSeconds = 30;
constexpr uint32_t kDefaultMaxImageDimension = 2000;

const wchar_t kAccountFile[] = L"account.dat";
const wchar_t kEntropy[] = L"BoyRecogBeMyEyes.account.v1";

std::mutex g_accountMutex;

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

// 对应 Python 的 str(value)：字符串原样，其它类型取其 JSON 文本。
std::string Stringify(const json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_boolean()) return v.get<bool>() ? "True" : "False";
    return DumpJson(v);
}

[[noreturn]] void ThrowInvalidResponse() {
    throw PluginError(kApi, L"Be My Eyes 返回了无法识别的数据。");
}

// ------------------------------------------------------------------ 账号存储

struct StoredAccount {
    std::string token;
    std::wstring label;
};

StoredAccount ReadStored() {
    StoredAccount stored;
    std::string plain;
    if (!ReadProtectedFile(kAccountFile, kEntropy, &plain)) return stored;
    json j = json::parse(plain, nullptr, false);
    if (!j.is_object()) return stored;
    if (j.contains("token") && j["token"].is_string()) stored.token = j["token"].get<std::string>();
    if (j.contains("label") && j["label"].is_string()) stored.label = Utf8ToWide(j["label"].get<std::string>());
    return stored;
}

void WriteStored(const StoredAccount& stored) {
    json j = {{"token", stored.token}, {"label", WideToUtf8(stored.label)}};
    WriteProtectedFile(kAccountFile, kEntropy, DumpJson(j));
}

// 令牌被服务端判定失效后清除（仅当存储的令牌仍是失效的那一个）。
void ClearTokenIfMatches(const std::string& token) {
    std::lock_guard<std::mutex> lock(g_accountMutex);
    try {
        StoredAccount stored = ReadStored();
        if (stored.token == token) {
            stored.token.clear();
            WriteStored(stored);
        }
    } catch (const PluginError&) {
    }
}

// ------------------------------------------------------------------ HTTP 客户端

// 同一个 WinHTTP 会话句柄只在创建时做一次代理自动检测（WPAD），之后发出的请求都不会重新检测；
// 每次识别/追问都新建一个 Client（进而新建 HttpSession）就等于每次都重新测一次代理，没必要地
// 变慢。这里用进程内共享的单例，代理检测只在本插件被读屏加载后第一次调用时做一次。
HttpSession& SharedSession() {
    static HttpSession session(kUserAgentW, true);
    return session;
}

class Client {
public:
    explicit Client(std::string token) : token_(std::move(token)), session_(SharedSession()) {}

    const std::string& token() const { return token_; }

    HttpHeaders BaseHeaders() const {
        return {{"User-Agent", kUserAgent},
                {"bemyeyes-app-secret", kAppSecret},
                {"Accept-Language", "zh-CN"}};
    }
    HttpHeaders AuthHeaders() const {
        HttpHeaders h = BaseHeaders();
        h.emplace_back("Authorization", "Token " + token_);
        return h;
    }

    // 发送请求并把 HTTP 错误映射为带中文说明的 PluginError。
    HttpResponse Send(HttpRequest request, bool authenticated) {
        HttpResponse response = session_.Send(request);
        if (response.status >= 400) {
            if (authenticated && response.status == 401) {
                ClearTokenIfMatches(token_);
                throw PluginError(kAuth, L"Be My Eyes 登录已过期，请重新登录。", 401);
            }
            if (authenticated && response.status == 403) {
                throw PluginError(kApi, L"Be My Eyes 拒绝了对此资源的访问。", 403);
            }
            ThrowForHttpStatus(response);
        }
        return response;
    }

    json ApiRequest(const std::string& method, const std::string& path, const json* body = nullptr,
                    bool authenticated = true) {
        HttpRequest req;
        req.method = method;
        req.url = std::string(kApiBase) + path;
        req.headers = authenticated ? AuthHeaders() : BaseHeaders();
        req.receiveTimeoutMs = kRequestTimeoutMs;
        req.connectTimeoutMs = kRequestTimeoutMs;
        if (body) {
            req.body = DumpJson(*body);
            req.contentType = "application/json";
        }
        HttpResponse response = Send(std::move(req), authenticated);
        json result = json::parse(response.body, nullptr, false);
        if (!result.is_object()) ThrowInvalidResponse();
        return result;
    }

    std::string GatewayRequest(const std::string& method, const std::string& sid, const std::string* data,
                               AbortToken* abort, int receiveTimeoutMs) {
        HttpRequest req;
        req.method = method;
        req.url = std::string(kGatewayBase) + "socket/?EIO=4&transport=polling";
        if (!sid.empty()) req.url += "&sid=" + UrlEncode(sid);
        req.headers = AuthHeaders();
        if (data) req.body = *data;
        req.abortToken = abort;
        req.receiveTimeoutMs = receiveTimeoutMs;
        req.connectTimeoutMs = kRequestTimeoutMs;
        return Send(std::move(req), true).body;
    }

    void UploadImage(const json& upload, const std::vector<uint8_t>& bytes, const std::string& mime) {
        json url = upload.value("url", json());
        json fields = upload.value("fields", json());
        json imageId = upload.value("chat_image_id", json());
        bool valid = url.is_string() && fields.is_object() && imageId.is_number_integer() &&
                     imageId.get<int64_t>() > 0;
        std::string urlText;
        if (valid) {
            urlText = url.get<std::string>();
            // 只允许 https 且不带用户信息的上传地址。
            valid = urlText.rfind("https://", 0) == 0;
            size_t hostEnd = urlText.find_first_of("/?#", 8);
            std::string authority = urlText.substr(8, hostEnd == std::string::npos ? std::string::npos : hostEnd - 8);
            valid = valid && !authority.empty() && authority.find('@') == std::string::npos;
        }
        if (!valid) throw PluginError(kApi, L"Be My Eyes 返回了无效的图片上传配置。");

        MultipartBody form;
        bool hasContentType = false;
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            if (it.key() == "Content-Type") hasContentType = true;
            form.AddField(it.key(), Stringify(it.value()));
        }
        if (!hasContentType) form.AddField("Content-Type", mime);
        form.AddFile("file", "file", mime, bytes.data(), bytes.size());

        HttpRequest req;
        req.method = "POST";
        req.url = urlText;
        req.headers = {{"User-Agent", kUserAgent}};
        req.contentType = form.ContentType();
        req.body = form.Finish();
        req.connectTimeoutMs = kRequestTimeoutMs;
        req.sendTimeoutMs = 120000;
        req.receiveTimeoutMs = 120000;
        Send(std::move(req), false);
    }

private:
    std::string token_;
    HttpSession& session_;
};

// ------------------------------------------------------------------ 网关（Engine.IO 长轮询）

class Gateway {
public:
    explicit Gateway(Client& client) : client_(client) {}
    ~Gateway() { Close(); }

    void Open() {
        if (client_.token().empty()) {
            throw PluginError(kAuth, L"请先在引擎设置中登录 Be My Eyes 账号。");
        }
        std::string opening = client_.GatewayRequest("GET", "", nullptr, nullptr, kRequestTimeoutMs);
        opening = opening.substr(0, opening.find('\x1e'));
        if (opening.empty() || opening[0] != '0') {
            throw PluginError(kApi, L"Be My Eyes 返回了无效的网关会话。");
        }
        json open = json::parse(opening.substr(1), nullptr, false);
        if (!open.is_object() || !open.contains("sid") || !open["sid"].is_string() ||
            open["sid"].get<std::string>().empty()) {
            throw PluginError(kApi, L"Be My Eyes 返回了无效的网关会话。");
        }
        sid_ = open["sid"].get<std::string>();

        if (Write("40") != "ok") {
            throw PluginError(kApi, L"Be My Eyes 网关身份验证失败。");
        }
        reader_ = std::thread([this]() { PollLoop(); });

        bool authenticated = Wait(kGatewayAuthTimeoutSeconds, [](const json& ev) {
            return ev.is_array() && !ev.empty() && ev[0].is_string() && ev[0].get<std::string>() == "AUTHENTICATED";
        });
        if (!authenticated) {
            throw PluginError(kApi, L"Be My Eyes 网关身份验证没有得到确认。");
        }
        Write("42[\"ENABLE_CHAT\",\"{}\"]");
    }

    // 等待机器人（非用户）在指定聊天里发来的第一条非空消息。
    std::wstring WaitForReply(int64_t chatId) {
        std::wstring result;
        bool got = Wait(kDescriptionTimeoutSeconds, [&](const json& ev) {
            if (!ev.is_array() || ev.size() != 2 || !ev[0].is_string() ||
                ev[0].get<std::string>() != "NEW_CHAT_MESSAGE") {
                return false;
            }
            const json& message = ev[1];
            if (!message.is_object()) return false;
            if (message.contains("user") && IsTruthy(message["user"])) return false;
            if (!message.contains("session") || !message["session"].is_number_integer() ||
                message["session"].get<int64_t>() != chatId) {
                return false;
            }
            if (!message.contains("data") || !message["data"].is_string()) return false;
            std::wstring text = TrimW(Utf8ToWide(message["data"].get<std::string>()));
            if (text.empty()) return false;
            result = std::move(text);
            return true;
        });
        if (!got) {
            throw PluginError(kTimeout, L"Be My Eyes 没有在限定时间内返回结果。");
        }
        return result;
    }

    void Close() {
        if (closed_) return;
        closed_ = true;
        stopped_ = true;
        if (!sid_.empty()) {
            try {
                std::lock_guard<std::mutex> lock(writeMutex_);
                const std::string bye = "1";
                client_.GatewayRequest("POST", sid_, &bye, nullptr, 5000);
            } catch (...) {
            }
        }
        pollAbort_.Abort();
        if (reader_.joinable()) reader_.join();
    }

private:
    struct Item {
        json event;
        std::unique_ptr<PluginError> error;
    };

    // Engine.IO 要求同一时刻只有一个 POST 在途。
    std::string Write(const std::string& data) {
        std::lock_guard<std::mutex> lock(writeMutex_);
        if (stopped_) return std::string();
        return client_.GatewayRequest("POST", sid_, &data, nullptr, kRequestTimeoutMs);
    }

    void Push(Item item) {
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            queue_.push_back(std::move(item));
        }
        queueCv_.notify_all();
    }

    void PollLoop() {
        try {
            while (!stopped_) {
                std::string text = client_.GatewayRequest("GET", sid_, nullptr, &pollAbort_, kPollTimeoutMs);
                if (stopped_) return;
                if (text.empty()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
                size_t start = 0;
                while (start <= text.size()) {
                    size_t end = text.find('\x1e', start);
                    if (end == std::string::npos) end = text.size();
                    std::string packet = text.substr(start, end - start);
                    start = end + 1;
                    if (stopped_) return;
                    if (packet == "2") {  // ping → pong
                        Write("3");
                        continue;
                    }
                    if (packet == "1" || packet == "41" || packet.rfind("44", 0) == 0) {
                        throw PluginError(kApi, L"Be My Eyes 聊天连接已关闭，请重试。");
                    }
                    if (packet.rfind("42", 0) != 0) continue;
                    json event = json::parse(packet.substr(2), nullptr, false);
                    if (event.is_array() && !event.empty() && event[0].is_string()) {
                        Item item;
                        item.event = std::move(event);
                        Push(std::move(item));
                    }
                }
            }
        } catch (const PluginError& e) {
            if (!stopped_) {
                Item item;
                item.error = std::make_unique<PluginError>(e);
                Push(std::move(item));
            }
        } catch (...) {
            if (!stopped_) {
                Item item;
                item.error = std::make_unique<PluginError>(kInternal, L"Be My Eyes 聊天连接发生未知错误。");
                Push(std::move(item));
            }
        }
    }

    // 持续取事件交给 handler，直到 handler 返回 true（成功）或超时（false）。
    bool Wait(int timeoutSeconds, const std::function<bool(const json&)>& handler) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
        std::unique_lock<std::mutex> lock(queueMutex_);
        for (;;) {
            while (queue_.empty()) {
                if (queueCv_.wait_until(lock, deadline) == std::cv_status::timeout && queue_.empty()) return false;
            }
            Item item = std::move(queue_.front());
            queue_.pop_front();
            if (item.error) throw PluginError(*item.error);
            lock.unlock();
            bool done = handler(item.event);
            lock.lock();
            if (done) return true;
        }
    }

    Client& client_;
    std::string sid_;
    std::thread reader_;
    AbortToken pollAbort_;
    std::atomic<bool> stopped_{false};
    bool closed_ = false;
    std::mutex writeMutex_;
    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<Item> queue_;
};

int64_t ToInt(const json& v, int64_t fallback) {
    try {
        if (v.is_number_integer()) return v.get<int64_t>();
        if (v.is_number_float()) return static_cast<int64_t>(v.get<double>());
        if (v.is_string()) return std::stoll(v.get<std::string>());
    } catch (...) {
    }
    return fallback;
}

// ------------------------------------------------------------------ 追问缓存

struct CacheEntry {
    std::string key;
    int64_t chatId;
    bool busy;
};
std::mutex g_cacheMutex;
std::vector<CacheEntry> g_cache;  // 最近使用的在末尾
constexpr size_t kMaxCachedChats = 16;

}  // namespace

// ---------------------------------------------------------------- 公共接口

bool LoadAccount(Account* account) {
    std::lock_guard<std::mutex> lock(g_accountMutex);
    StoredAccount stored = ReadStored();
    account->token = stored.token;
    account->label = stored.label;
    return !stored.token.empty();
}

std::wstring LoadAccountLabel() {
    std::lock_guard<std::mutex> lock(g_accountMutex);
    try {
        return ReadStored().label;
    } catch (const PluginError&) {
        return L"";
    }
}

void SaveAccount(const Account& account) {
    std::lock_guard<std::mutex> lock(g_accountMutex);
    StoredAccount stored;
    stored.token = account.token;
    stored.label = account.label;
    WriteStored(stored);
}

void ClearAccount() {
    std::lock_guard<std::mutex> lock(g_accountMutex);
    StoredAccount stored;
    try {
        stored = ReadStored();
    } catch (const PluginError&) {
    }
    stored.token.clear();
    WriteStored(stored);
}

Account Login(const std::wstring& email, const std::wstring& password) {
    if (TrimW(email).empty() || password.empty()) {
        throw PluginError(kAuth, L"请输入邮箱和密码。");
    }
    Client client("");
    json body = {{"email", WideToUtf8(TrimW(email))},
                 {"password", WideToUtf8(password)},
                 {"extra",
                  {{"device_type", "android"},
                   {"screen_reader_enabled", true},
                   {"content_size", "1.15"},
                   {"accesibility_content_size_enabled", false}}}};
    json result;
    try {
        result = client.ApiRequest("POST", "auth/login-email", &body, false);
    } catch (const PluginError& e) {
        if (e.hasServiceCode() && (e.serviceCode() == 401 || e.serviceCode() == 403)) {
            throw PluginError(kAuth, L"邮箱或密码不正确，或账号暂时无法登录。（HTTP " +
                                         std::to_wstring(e.serviceCode()) + L"）");
        }
        throw;
    }
    if (result.contains("email_verification_required") && IsTruthy(result["email_verification_required"])) {
        throw PluginError(kAuth, L"请先验证 Be My Eyes 账号的邮箱后再登录。");
    }
    if (result.contains("password_change_required") && IsTruthy(result["password_change_required"])) {
        throw PluginError(kAuth, L"请先修改 Be My Eyes 账号的密码后再登录。");
    }
    if (!result.contains("token") || !result["token"].is_string() ||
        TrimA(result["token"].get<std::string>()).empty()) {
        throw PluginError(kAuth, L"Be My Eyes 登录返回了无效的数据。");
    }
    Account account;
    account.token = result["token"].get<std::string>();
    std::wstring mail = TrimW(email);
    if (result.contains("user") && result["user"].is_object()) {
        const json& user = result["user"];
        auto field = [&](const char* name) {
            if (!user.contains(name) || user[name].is_null()) return std::wstring();
            return TrimW(Utf8ToWide(Stringify(user[name])));
        };
        std::wstring name = TrimW(field("first_name") + L" " + field("last_name"));
        std::wstring userMail = field("email");
        if (!userMail.empty()) mail = userMail;
        account.label = name.empty() ? mail : name + L" <" + mail + L">";
    } else {
        account.label = mail;
    }
    return account;
}

Description DescribeImage(const std::string& token, const void* image, size_t size) {
    Client client(token);
    Gateway gateway(client);
    gateway.Open();

    json userConfig = client.ApiRequest("GET", "app-config/user");
    int64_t maxDim = ToInt(userConfig.value("chat_image_max_dimension", json()), 0);
    if (maxDim <= 0) maxDim = kDefaultMaxImageDimension;
    std::string type = "png";
    if (userConfig.contains("chat_image_type") && userConfig["chat_image_type"].is_string()) {
        std::string t = ToLowerAscii(userConfig["chat_image_type"].get<std::string>());
        type = (t == "jpg" || t == "jpeg") ? "jpeg" : "png";
    }
    EncodedImage prepared = ResizeAndEncode(image, size, static_cast<uint32_t>(maxDim), type == "jpeg");

    json chatRequest = {{"context", "chat"}};
    json chat = client.ApiRequest("POST", "chats", &chatRequest);
    if (!chat.contains("id") || !chat["id"].is_number_integer() || chat["id"].get<int64_t>() <= 0) {
        throw PluginError(kApi, L"Be My Eyes 无法创建聊天。");
    }
    int64_t chatId = chat["id"].get<int64_t>();

    json uploadRequest = {{"format", type}, {"width", prepared.width}, {"height", prepared.height}};
    json upload = client.ApiRequest("POST", "chats/" + std::to_string(chatId) + "/request-image-upload",
                                    &uploadRequest);
    client.UploadImage(upload, prepared.bytes, "image/" + type);

    json message = {{"role", "user"}, {"type", "text"}, {"chat_image_id", upload["chat_image_id"]}};
    json sent = client.ApiRequest("POST", "chats/" + std::to_string(chatId) + "/messages", &message);
    bool uploaded = sent.contains("images") && sent["images"].is_array() && !sent["images"].empty() &&
                    sent["images"][0].is_object() && sent["images"][0].contains("upload_finished") &&
                    IsTruthy(sent["images"][0]["upload_finished"]);
    if (!uploaded) {
        throw PluginError(kApi, L"Be My Eyes 无法确认图片已上传完成。");
    }
    Description result;
    result.text = gateway.WaitForReply(chatId);
    result.chatId = chatId;
    return result;
}

std::wstring AskQuestion(const std::string& token, int64_t chatId, const std::wstring& question) {
    Client client(token);
    Gateway gateway(client);
    gateway.Open();
    json message = {{"role", "user"}, {"type", "text"}, {"data", WideToUtf8(question)}};
    client.ApiRequest("POST", "chats/" + std::to_string(chatId) + "/messages", &message);
    return gateway.WaitForReply(chatId);
}

std::string MakeChatKey(const void* image, size_t size, const std::wstring& firstAnswer) {
    std::string answer = WideToUtf8(TrimW(firstAnswer));
    return Sha256Hex(image, size) + ":" + Sha256Hex(answer.data(), answer.size());
}

void RememberChat(const std::string& key, int64_t chatId) {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    for (auto it = g_cache.begin(); it != g_cache.end(); ++it) {
        if (it->key == key) {
            g_cache.erase(it);
            break;
        }
    }
    g_cache.push_back({key, chatId, false});
    while (g_cache.size() > kMaxCachedChats) g_cache.erase(g_cache.begin());
}

bool AcquireChat(const std::string& key, int64_t* chatId) {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    for (auto& entry : g_cache) {
        if (entry.key == key) {
            if (entry.busy) return false;
            entry.busy = true;
            *chatId = entry.chatId;
            return true;
        }
    }
    return false;
}

void ReleaseChat(const std::string& key, bool keep) {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    for (auto it = g_cache.begin(); it != g_cache.end(); ++it) {
        if (it->key == key) {
            if (keep) {
                it->busy = false;
            } else {
                g_cache.erase(it);
            }
            return;
        }
    }
}

}  // namespace boy::bemyeyes
