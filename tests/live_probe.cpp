// 实机探针（需联网，默认不随 ctest 运行）。
//
// 1. 总是执行：用一组明显虚假的账号分别调用 Be My Eyes / 白描的登录接口，验证 TLS、JSON、错误映射是否正常。
// 2. 提供环境变量时执行完整流程（会真正调用服务、消耗额度）：
//      BOY_BMY_EMAIL / BOY_BMY_PASSWORD            Be My Eyes 登录 → 描述图片 → 追问
//      BOY_BAIMIAO_ACCOUNT / BOY_BAIMIAO_PASSWORD  白描登录 → 文字识别 → 公式识别
//    以及图片路径参数。
//
// 用法：live_probe [图片文件路径]
// 登录令牌保存在 BOYRECOG_CONFIG_DIR（默认 .\live_probe_config），不会写入真实的“文档”目录。

#include <windows.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "baimiao.h"
#include "baimiao_result.h"
#include "bemyeyes.h"
#include "image.h"
#include "util.h"

using namespace boy;

static std::wstring Env(const wchar_t* name) {
    wchar_t buffer[2048];
    DWORD n = GetEnvironmentVariableW(name, buffer, 2048);
    return (n > 0 && n < 2048) ? std::wstring(buffer, n) : std::wstring();
}

static void Print(const std::wstring& line) {
    std::string utf8 = WideToUtf8(line) + "\n";
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}

static std::vector<char> ReadFileBytes(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

int wmain(int argc, wchar_t** argv) {
    if (Env(L"BOYRECOG_CONFIG_DIR").empty()) SetEnvironmentVariableW(L"BOYRECOG_CONFIG_DIR", L".\\live_probe_config");
    int failures = 0;

    // ---- 1. 虚假账号：应得到“登录失败”而不是崩溃或网络层异常 ----
    try {
        bemyeyes::Login(L"not-a-real-user@example.invalid", L"not-a-real-password");
        Print(L"[异常] Be My Eyes 虚假账号居然登录成功");
        ++failures;
    } catch (const PluginError& e) {
        Print(L"[Be My Eyes] 虚假账号登录被拒绝（预期）：code=" + std::to_wstring(e.code()) + L"  " + e.message());
        if (e.code() == kNetwork || e.code() == kTimeout) ++failures;  // 网络层失败说明链路有问题
    }
    try {
        baimiao::Login(L"not-a-real-user@example.invalid", L"not-a-real-password");
        Print(L"[异常] 白描虚假账号居然登录成功");
        ++failures;
    } catch (const PluginError& e) {
        Print(L"[白描] 虚假账号登录被拒绝（预期）：code=" + std::to_wstring(e.code()) + L"  " + e.message());
        if (e.code() == kNetwork || e.code() == kTimeout) ++failures;
    }

    // ---- 2. 真实账号：完整流程 ----
    std::wstring imagePath = argc > 1 ? argv[1] : L"";
    std::vector<char> image;
    if (!imagePath.empty()) image = ReadFileBytes(imagePath);

    std::wstring bmyEmail = Env(L"BOY_BMY_EMAIL"), bmyPassword = Env(L"BOY_BMY_PASSWORD");
    if (!bmyEmail.empty() && !bmyPassword.empty() && !image.empty()) {
        try {
            bemyeyes::Account account = bemyeyes::Login(bmyEmail, bmyPassword);
            Print(L"[Be My Eyes] 登录成功：" + account.label);
            bemyeyes::Description d = bemyeyes::DescribeImage(account.token, image.data(), image.size());
            Print(L"[Be My Eyes] 描述：" + d.text);
            std::wstring answer = bemyeyes::AskQuestion(account.token, d.chatId, L"图片里最显眼的是什么？");
            Print(L"[Be My Eyes] 追问回答：" + answer);
        } catch (const PluginError& e) {
            Print(L"[Be My Eyes] 失败：code=" + std::to_wstring(e.code()) + L"  " + e.message());
            ++failures;
        }
    } else {
        Print(L"[Be My Eyes] 未提供 BOY_BMY_EMAIL / BOY_BMY_PASSWORD 或图片，跳过完整流程。");
    }

    std::wstring bmAccount = Env(L"BOY_BAIMIAO_ACCOUNT"), bmPassword = Env(L"BOY_BAIMIAO_PASSWORD");
    if (!bmAccount.empty() && !bmPassword.empty() && !image.empty()) {
        try {
            baimiao::Login(bmAccount, bmPassword);
            std::wstring label;
            int vip = -1;
            baimiao::GetStoredAccount(&label, &vip);
            Print(L"[白描] 登录成功：" + label + L" " + baimiao::MembershipName(vip));
            EncodedImage png = ToPng(image.data(), image.size());
            nlohmann::json ocr = baimiao::RecognizeImage(png.bytes.data(), png.bytes.size());
            Print(L"[白描] 文字识别：\n" + baimiao::ExtractText(ocr));
            for (const baimiao::TextItem& item : baimiao::ToTextItems(ocr, png.width, png.height)) {
                Print(L"  (" + std::to_wstring(item.left) + L"," + std::to_wstring(item.top) + L")-(" +
                      std::to_wstring(item.right) + L"," + std::to_wstring(item.bottom) + L") " + item.text);
            }
            nlohmann::json formula = baimiao::RecognizeFormula(png.bytes.data(), png.bytes.size());
            Print(L"[白描] 公式识别：\n" + baimiao::ExtractFormulaMarkdown(formula));
            baimiao::Logout();
            Print(L"[白描] 已退出登录");
        } catch (const PluginError& e) {
            Print(L"[白描] 失败：code=" + std::to_wstring(e.code()) + L"  " + e.message());
            ++failures;
        }
    } else {
        Print(L"[白描] 未提供 BOY_BAIMIAO_ACCOUNT / BOY_BAIMIAO_PASSWORD 或图片，跳过完整流程。");
    }

    Print(failures ? L"live_probe: 有失败项" : L"live_probe: 完成");
    return failures ? 1 : 0;
}
