// 账号登录设置对话框（纯 Win32 标准控件，读屏友好）。
#pragma once

#include <functional>
#include <string>

#include "util.h"

namespace boy {

struct AccountDialogConfig {
    std::wstring title;           // 窗口标题
    std::wstring accountLabel;    // 账号输入框前的标签，如 L"邮箱(&E):"
    std::wstring passwordLabel;   // 密码标签，如 L"密码(&P):"
    std::wstring note;            // 底部说明（隐私/风险提示）
    std::wstring prefillAccount;  // 预填账号

    // 返回当前登录状态描述；未登录返回空字符串。在界面线程调用。
    std::function<std::wstring()> loggedInStatus;
    // 在后台线程执行；成功返回提示文字，失败抛出 PluginError。
    std::function<std::wstring(const std::wstring& account, const std::wstring& password)> login;
    // 在后台线程执行；失败抛出 PluginError。
    std::function<void()> logout;
};

// 模态显示，关闭后返回。创建失败抛出 PluginError。
void ShowAccountDialog(const AccountDialogConfig& config);

}  // namespace boy
