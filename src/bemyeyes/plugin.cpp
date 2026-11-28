// BoyRecogBeMyEyes：保益悦听 Be My AI 图片描述插件。
//
// 引擎：Be My AI
// 能力：详细图片描述（1024）+ 图片追问（BoyRecogImageChat）
// Be My AI 不支持自定义提示词和流式输出；提示词仅按接口约定原样回传。

#include <windows.h>

#include <atomic>
#include <cwchar>
#include <string>

#include "bemyeyes.h"
#include "boyrecog.h"
#include "dialog.h"
#include "image.h"
#include "store.h"

using namespace boy;

namespace {

const wchar_t kEngineName[] = L"Be My AI";
const wchar_t kDefaultPrompt[] = L"请详细描述这张图片。";

std::atomic<bool> g_initialized{false};

bool IsOurEngine(const wchar_t* name) {
    return name && std::wcscmp(name, kEngineName) == 0;
}

bool ImageValid(const char* data, size_t size) {
    return data != nullptr && size > 0;
}

// 把追问历史整理成发给 Be My AI 的单条文字（用于缓存未命中、需要新开聊天的情况）。
std::wstring ComposeQuestionWithHistory(const BoyRecogMessage* messages, size_t count) {
    std::wstring question = messages[count - 1].text;
    if (count == 1) return question;
    std::wstring text = L"以下是我们之前围绕这张图片的对话，供你参考：\n";
    for (size_t i = 0; i + 1 < count; ++i) {
        text += (messages[i].role == BoyRecogMessageAssistant) ? L"助手：" : L"用户：";
        text += messages[i].text;
        text += L"\n";
    }
    text += L"\n请结合以上对话回答我的新问题：\n" + question;
    return text;
}

bool RequireAccount(bemyeyes::Account* account) {
    return bemyeyes::LoadAccount(account) && !account->token.empty();
}

std::wstring AccountStatus() {
    bemyeyes::Account account;
    if (!bemyeyes::LoadAccount(&account)) return L"";
    if (account.label.empty()) return L"当前状态：已登录。";
    return L"当前状态：已登录。\r\n账号：" + account.label;
}

std::wstring EmailFromLabel(const std::wstring& label) {
    size_t lt = label.find(L'<');
    size_t gt = label.find(L'>', lt == std::wstring::npos ? 0 : lt);
    if (lt != std::wstring::npos && gt != std::wstring::npos && gt > lt) return label.substr(lt + 1, gt - lt - 1);
    return label.find(L'@') != std::wstring::npos ? label : L"";
}

}  // namespace

extern "C" {

int __cdecl BoyRecogInit() {
    g_initialized = true;
    return 0;
}

int __cdecl BoyRecogUninit() {
    g_initialized = false;
    return 0;
}

int __cdecl BoyRecogGetEngineList(BoyRecogEngineListCallback callback, void* userData) {
    if (!g_initialized || !callback) return kInvalidArg;
    try {
        BoyRecogEngineInfo info = {kEngineName, BOY_RECOG_CAP_IMAGE_DETAILED};
        callback(&info, 1, userData);
        return 0;
    } catch (...) {
        return kInternal;
    }
}

int __cdecl BoyRecogDescribeImage(const wchar_t* engineName, const char* imageData, size_t imageSize,
                                  BoyRecogDescriptionDetail detail, BoyRecogImageDescriptionCallback callback,
                                  void* userData) {
    if (!g_initialized || !callback || !IsOurEngine(engineName) || !ImageValid(imageData, imageSize)) {
        return kInvalidArg;
    }
    if (detail != BOY_RECOG_DESCRIPTION_DETAILED) return kUnsupported;  // 只支持详细描述
    try {
        bemyeyes::Account account;
        if (!RequireAccount(&account)) {
            DebugLog(L"Be My AI: 尚未登录");
            return kAuth;
        }
        bemyeyes::Description description = bemyeyes::DescribeImage(account.token, imageData, imageSize);
        bemyeyes::RememberChat(bemyeyes::MakeChatKey(imageData, imageSize, description.text), description.chatId);
        callback(description.text.c_str(), kDefaultPrompt, true, userData);
        return 0;
    } catch (const PluginError& e) {
        DebugLog(L"Be My AI 描述失败：" + e.message());
        return e.code() ? e.code() : kInternal;
    } catch (...) {
        return kInternal;
    }
}

int __cdecl BoyRecogImageChat(const wchar_t* engineName, const char* imageData, size_t imageSize,
                              const wchar_t* prompt, const BoyRecogMessage* messages, size_t messageCount,
                              BoyRecogImageChatCallback callback, void* userData) {
    if (!g_initialized || !callback || !IsOurEngine(engineName) || !ImageValid(imageData, imageSize)) {
        return kInvalidArg;
    }
    if (messageCount > 0 && !messages) return kInvalidArg;
    for (size_t i = 0; i < messageCount; ++i) {
        if (!messages[i].text) return kInvalidArg;
        if (messages[i].role != BoyRecogMessageUser && messages[i].role != BoyRecogMessageAssistant) {
            return kInvalidArg;
        }
    }
    // 输入提示词非空时必须原样回传；为空时才补默认值。
    std::wstring actualPrompt = (prompt && *prompt) ? std::wstring(prompt) : std::wstring(kDefaultPrompt);
    try {
        bemyeyes::Account account;
        if (!RequireAccount(&account)) {
            // 先把实际提示词交给读屏，再报错（接口约定）。
            callback(L"", actualPrompt.c_str(), true, userData);
            return kAuth;
        }

        if (messageCount == 0) {
            // 首轮：等价于一次详细描述。
            bemyeyes::Description description = bemyeyes::DescribeImage(account.token, imageData, imageSize);
            bemyeyes::RememberChat(bemyeyes::MakeChatKey(imageData, imageSize, description.text),
                                   description.chatId);
            callback(description.text.c_str(), actualPrompt.c_str(), true, userData);
            return 0;
        }

        if (messages[messageCount - 1].role != BoyRecogMessageUser) return kInvalidArg;
        const std::wstring question = messages[messageCount - 1].text;
        if (TrimW(question).empty()) return kInvalidArg;

        // 追问：优先沿用首轮描述时创建的聊天；缓存没有（例如插件被重新加载）时新开聊天并带上历史。
        std::string key = bemyeyes::MakeChatKey(imageData, imageSize, messages[0].text);
        std::wstring answer;
        int64_t chatId = 0;
        if (bemyeyes::AcquireChat(key, &chatId)) {
            try {
                answer = bemyeyes::AskQuestion(account.token, chatId, question);
            } catch (...) {
                // 提问可能已送达，迟到的回答会污染后续对话，因此丢弃这个聊天。
                bemyeyes::ReleaseChat(key, false);
                throw;
            }
            bemyeyes::ReleaseChat(key, true);
        } else {
            bemyeyes::Description fresh = bemyeyes::DescribeImage(account.token, imageData, imageSize);
            answer = bemyeyes::AskQuestion(account.token, fresh.chatId,
                                           ComposeQuestionWithHistory(messages, messageCount));
            bemyeyes::RememberChat(key, fresh.chatId);
        }
        callback(answer.c_str(), actualPrompt.c_str(), true, userData);
        return 0;
    } catch (const PluginError& e) {
        DebugLog(L"Be My AI 追问失败：" + e.message());
        return e.code() ? e.code() : kInternal;
    } catch (...) {
        return kInternal;
    }
}

int __cdecl BoyRecogSettings(const wchar_t* engineName) {
    if (!g_initialized || !IsOurEngine(engineName)) return kInvalidArg;
    try {
        AccountDialogConfig config;
        config.title = L"Be My AI 设置";
        config.accountLabel = L"邮箱(&E):";
        config.passwordLabel = L"密码(&P):";
        config.note =
            L"登录 Be My Eyes 账号后即可使用。密码不会被保存，只保存登录令牌（由 Windows DPAPI 加密，仅当前 Windows "
            L"用户可读）。图片和问题会发送给 Be My Eyes，服务可用性、账号限制由 Be My Eyes 决定，请避免发送敏感信息。";
        config.prefillAccount = EmailFromLabel(bemyeyes::LoadAccountLabel());
        config.loggedInStatus = []() { return AccountStatus(); };
        config.login = [](const std::wstring& email, const std::wstring& password) {
            bemyeyes::Account account = bemyeyes::Login(email, password);
            bemyeyes::SaveAccount(account);
            return L"登录成功。\r\n账号：" + account.label;
        };
        config.logout = []() { bemyeyes::ClearAccount(); };
        ShowAccountDialog(config);
        return 0;
    } catch (const PluginError& e) {
        DebugLog(L"Be My AI 设置窗口失败：" + e.message());
        return e.code() ? e.code() : kInternal;
    } catch (...) {
        return kInternal;
    }
}

}  // extern "C"
