// BoyRecogBaimiao：保益悦听白描文字识别 / 公式识别插件。
//
// 引擎：
//   白描文字识别  OCR（1）+ PDF 识别（4）+ 带位置的结构化 OCR（32）
//   白描公式识别  OCR（1）+ PDF 识别（4），输出文字与 LaTeX 公式
// 没有声明自动识别（2）：白描是需要登录、有额度限制的未公开网页接口，
// 读屏监视场景会反复调用，容易耗尽额度甚至触发账号限制。如需开启，改 kOcrCapabilities 即可。

#include <windows.h>

#include <atomic>
#include <cwchar>
#include <string>

#include "baimiao.h"
#include "baimiao_result.h"
#include "boyrecog.h"
#include "dialog.h"
#include "image.h"
#include "store.h"

using namespace boy;

namespace {

const wchar_t kOcrEngine[] = L"白描文字识别";
const wchar_t kFormulaEngine[] = L"白描公式识别";

const BoyRecogCapabilities kOcrCapabilities =
    BOY_RECOG_CAP_OCR | BOY_RECOG_CAP_PDF_OCR | BOY_RECOG_CAP_OCR_POSITION;
const BoyRecogCapabilities kFormulaCapabilities = BOY_RECOG_CAP_OCR | BOY_RECOG_CAP_PDF_OCR;

std::atomic<bool> g_initialized{false};

enum class Engine { kNone, kOcr, kFormula };

Engine FindEngine(const wchar_t* name) {
    if (!name) return Engine::kNone;
    if (std::wcscmp(name, kOcrEngine) == 0) return Engine::kOcr;
    if (std::wcscmp(name, kFormulaEngine) == 0) return Engine::kFormula;
    return Engine::kNone;
}

std::wstring AccountStatus() {
    std::wstring label;
    int vip = -1;
    if (!baimiao::GetStoredAccount(&label, &vip)) return L"";
    std::wstring status = L"当前状态：已登录。";
    std::wstring membership = baimiao::MembershipName(vip);
    if (!label.empty() || !membership.empty()) {
        status += L"\r\n账号：" + label;
        if (!membership.empty()) status += label.empty() ? membership : L"（" + membership + L"）";
    }
    return status;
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
        BoyRecogEngineInfo engines[2] = {{kOcrEngine, kOcrCapabilities}, {kFormulaEngine, kFormulaCapabilities}};
        callback(engines, 2, userData);
        return 0;
    } catch (...) {
        return kInternal;
    }
}

int __cdecl BoyRecogOcrText(const wchar_t* engineName, const char* imageData, size_t imageSize,
                            BoyRecogTextCallback callback, void* userData) {
    Engine engine = FindEngine(engineName);
    if (!g_initialized || !callback || engine == Engine::kNone || !imageData || imageSize == 0) {
        return kInvalidArg;
    }
    try {
        EncodedImage png = ToPng(imageData, imageSize);
        std::wstring text;
        if (engine == Engine::kFormula) {
            text = baimiao::ExtractFormulaMarkdown(baimiao::RecognizeFormula(png.bytes.data(), png.bytes.size()));
        } else {
            text = baimiao::ExtractText(baimiao::RecognizeImage(png.bytes.data(), png.bytes.size()));
        }
        callback(text.c_str(), userData);  // 没有识别到文字时回调空字符串
        return 0;
    } catch (const PluginError& e) {
        DebugLog(L"白描识别失败：" + e.message());
        return e.code() ? e.code() : kInternal;
    } catch (...) {
        return kInternal;
    }
}

int __cdecl BoyRecogOcrItems(const wchar_t* engineName, const char* imageData, size_t imageSize,
                             int includeOtherTypes, BoyRecogItemCallback callback, void* userData) {
    Engine engine = FindEngine(engineName);
    if (!g_initialized || !callback || engine == Engine::kNone || !imageData || imageSize == 0) {
        return kInvalidArg;
    }
    if (includeOtherTypes != 0 && includeOtherTypes != 1) return kInvalidArg;
    // 公式引擎没有位置信息；也不支持图标/图片等非文字项目（未声明能力 64）。
    if (engine != Engine::kOcr || includeOtherTypes == 1) return kUnsupported;
    try {
        EncodedImage png = ToPng(imageData, imageSize);
        nlohmann::json result = baimiao::RecognizeImage(png.bytes.data(), png.bytes.size());
        // 先整理完再逐项回调：失败只会发生在回调之前，不会留下半截结果。
        std::vector<baimiao::TextItem> items = baimiao::ToTextItems(result, png.width, png.height);
        for (const baimiao::TextItem& item : items) {
            BoyRecogRect box = {item.left, item.top, item.right, item.bottom};
            callback(BOY_RECOG_ITEM_TEXT, item.text.c_str(), &box, nullptr, 0, userData);
        }
        return 0;
    } catch (const PluginError& e) {
        DebugLog(L"白描识别失败：" + e.message());
        return e.code() ? e.code() : kInternal;
    } catch (...) {
        return kInternal;
    }
}

int __cdecl BoyRecogSettings(const wchar_t* engineName) {
    if (!g_initialized || FindEngine(engineName) == Engine::kNone) return kInvalidArg;
    try {
        AccountDialogConfig config;
        config.title = L"白描设置";
        config.accountLabel = L"账号(&A):";
        config.passwordLabel = L"密码(&P):";
        config.note =
            L"账号可以是邮箱或手机号。白描文字识别和公式识别共用同一个登录。密码不会被保存，只保存登录令牌和设备标识"
            L"（由 Windows DPAPI 加密，仅当前 Windows 用户可读）。本插件使用白描网页版的非公开接口，接口可能随时变化，"
            L"设备数量、额度和功能由白描决定；退出登录只清除本机的登录，不保证白描账号下的设备被注销，"
            L"不再使用的设备请在白描手机 App 中退出。图片会发送给白描，请避免识别敏感内容。";
        config.loggedInStatus = []() { return AccountStatus(); };
        config.login = [](const std::wstring& account, const std::wstring& password) {
            baimiao::Login(account, password);
            std::wstring status = AccountStatus();
            return status.empty() ? std::wstring(L"登录成功。") : L"登录成功。" + status.substr(std::wcslen(L"当前状态：已登录。"));
        };
        config.logout = []() { baimiao::Logout(); };
        ShowAccountDialog(config);
        return 0;
    } catch (const PluginError& e) {
        DebugLog(L"白描设置窗口失败：" + e.message());
        return e.code() ? e.code() : kInternal;
    } catch (...) {
        return kInternal;
    }
}

}  // extern "C"
