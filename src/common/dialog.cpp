#include "dialog.h"

#include <windows.h>

#include <memory>
#include <thread>
#include <vector>

#include "store.h"

namespace boy {

namespace {

enum ControlId {
    IDC_STATUS = 1001,
    IDC_ACCOUNT_LABEL = 1002,
    IDC_ACCOUNT = 1003,
    IDC_PASSWORD_LABEL = 1004,
    IDC_PASSWORD = 1005,
    IDC_NOTE = 1006,
    IDC_LOGIN = 1007,
    IDC_LOGOUT = 1008,
};

constexpr UINT WM_APP_DONE = WM_APP + 1;

// ---------------------------------------------------------------- 模板构造

class TemplateBuilder {
public:
    void Begin(const std::wstring& title, short cx, short cy) {
        Align(4);
        Put<DWORD>(DS_SETFONT | DS_MODALFRAME | DS_CENTER | DS_SETFOREGROUND | WS_POPUP | WS_CAPTION | WS_SYSMENU);
        Put<DWORD>(WS_EX_APPWINDOW);
        countOffset_ = buffer_.size();
        Put<WORD>(0);  // cdit，结束时回填
        Put<short>(0);
        Put<short>(0);
        Put<short>(cx);
        Put<short>(cy);
        Put<WORD>(0);  // 菜单
        Put<WORD>(0);  // 窗口类
        PutString(title);
        Put<WORD>(9);  // 字号
        PutString(L"Microsoft YaHei UI");
    }

    void AddItem(WORD atom, DWORD style, DWORD exStyle, short x, short y, short cx, short cy, WORD id,
                 const std::wstring& text) {
        Align(4);
        Put<DWORD>(style | WS_CHILD | WS_VISIBLE);
        Put<DWORD>(exStyle);
        Put<short>(x);
        Put<short>(y);
        Put<short>(cx);
        Put<short>(cy);
        Put<WORD>(id);
        Put<WORD>(0xFFFF);
        Put<WORD>(atom);
        PutString(text);
        Put<WORD>(0);  // 无创建数据
        ++count_;
    }

    const DLGTEMPLATE* Finish() {
        *reinterpret_cast<WORD*>(&buffer_[countOffset_]) = count_;
        return reinterpret_cast<const DLGTEMPLATE*>(buffer_.data());
    }

private:
    template <typename T>
    void Put(T value) {
        const BYTE* p = reinterpret_cast<const BYTE*>(&value);
        buffer_.insert(buffer_.end(), p, p + sizeof(T));
    }
    void PutString(const std::wstring& s) {
        for (wchar_t c : s) Put<WORD>(c);
        Put<WORD>(0);
    }
    void Align(size_t n) {
        while (buffer_.size() % n) buffer_.push_back(0);
    }

    std::vector<BYTE> buffer_;
    size_t countOffset_ = 0;
    WORD count_ = 0;
};

constexpr WORD kAtomButton = 0x0080;
constexpr WORD kAtomEdit = 0x0081;
constexpr WORD kAtomStatic = 0x0082;

// ------------------------------------------------------------------ 对话框

struct WorkResult {
    bool ok;
    std::wstring message;
};

struct Context {
    const AccountDialogConfig* config = nullptr;
    HWND hwnd = nullptr;
    bool loggedIn = false;
    bool busy = false;
    bool isLogout = false;
    std::thread worker;
};

void SetControlState(HWND dlg, int id, bool visible) {
    HWND h = GetDlgItem(dlg, id);
    if (!h) return;
    EnableWindow(h, visible);
    ShowWindow(h, visible ? SW_SHOW : SW_HIDE);
}

void ApplyState(Context* ctx) {
    HWND dlg = ctx->hwnd;
    std::wstring status = ctx->config->loggedInStatus ? ctx->config->loggedInStatus() : std::wstring();
    ctx->loggedIn = !status.empty();
    if (ctx->loggedIn) {
        SetDlgItemTextW(dlg, IDC_STATUS, status.c_str());
    } else {
        SetDlgItemTextW(dlg, IDC_STATUS, L"当前状态：未登录。请输入账号和密码后登录。");
    }
    SetControlState(dlg, IDC_ACCOUNT_LABEL, !ctx->loggedIn);
    SetControlState(dlg, IDC_ACCOUNT, !ctx->loggedIn);
    SetControlState(dlg, IDC_PASSWORD_LABEL, !ctx->loggedIn);
    SetControlState(dlg, IDC_PASSWORD, !ctx->loggedIn);
    SetControlState(dlg, IDC_LOGIN, !ctx->loggedIn);
    SetControlState(dlg, IDC_LOGOUT, ctx->loggedIn);

    if (ctx->loggedIn) {
        SendMessageW(dlg, DM_SETDEFID, IDCANCEL, 0);
        SetFocus(GetDlgItem(dlg, IDC_LOGOUT));
    } else {
        SendMessageW(dlg, DM_SETDEFID, IDC_LOGIN, 0);
        HWND account = GetDlgItem(dlg, IDC_ACCOUNT);
        bool hasAccount = GetWindowTextLengthW(account) > 0;
        SetFocus(hasAccount ? GetDlgItem(dlg, IDC_PASSWORD) : account);
    }
}

void SetBusy(Context* ctx, bool busy) {
    ctx->busy = busy;
    HWND dlg = ctx->hwnd;
    EnableWindow(GetDlgItem(dlg, IDC_ACCOUNT), !busy && !ctx->loggedIn);
    EnableWindow(GetDlgItem(dlg, IDC_PASSWORD), !busy && !ctx->loggedIn);
    EnableWindow(GetDlgItem(dlg, IDC_LOGIN), !busy && !ctx->loggedIn);
    EnableWindow(GetDlgItem(dlg, IDC_LOGOUT), !busy && ctx->loggedIn);
    if (busy) SetDlgItemTextW(dlg, IDC_STATUS, ctx->isLogout ? L"正在退出登录，请稍候……" : L"正在登录，请稍候……");
}

void StartWork(Context* ctx, std::function<std::wstring()> work) {
    SetBusy(ctx, true);
    HWND dlg = ctx->hwnd;
    ctx->worker = std::thread([dlg, work = std::move(work)]() {
        auto* result = new WorkResult{false, L""};
        try {
            result->message = work();
            result->ok = true;
        } catch (const PluginError& e) {
            result->message = e.message();
        } catch (...) {
            result->message = L"发生未知错误。";
        }
        if (!PostMessageW(dlg, WM_APP_DONE, 0, reinterpret_cast<LPARAM>(result))) delete result;
    });
}

void OnLogin(Context* ctx) {
    HWND dlg = ctx->hwnd;
    auto read = [dlg](int id) {
        int n = GetWindowTextLengthW(GetDlgItem(dlg, id));
        std::wstring s(static_cast<size_t>(n) + 1, L'\0');
        int got = GetDlgItemTextW(dlg, id, &s[0], n + 1);
        s.resize(static_cast<size_t>(got));
        return s;
    };
    std::wstring account = TrimW(read(IDC_ACCOUNT));
    std::wstring password = read(IDC_PASSWORD);
    if (account.empty() || password.empty()) {
        MessageBoxW(dlg, L"请输入账号和密码。", ctx->config->title.c_str(), MB_OK | MB_ICONWARNING);
        SetFocus(GetDlgItem(dlg, account.empty() ? IDC_ACCOUNT : IDC_PASSWORD));
        return;
    }
    SetDlgItemTextW(dlg, IDC_PASSWORD, L"");  // 立即清空界面上的密码
    ctx->isLogout = false;
    const AccountDialogConfig* cfg = ctx->config;
    StartWork(ctx, [cfg, account, password]() mutable {
        std::wstring pwd = std::move(password);
        std::wstring message = cfg->login(account, pwd);
        SecureZeroMemory(&pwd[0], pwd.size() * sizeof(wchar_t));
        return message;
    });
}

void OnLogout(Context* ctx) {
    HWND dlg = ctx->hwnd;
    if (MessageBoxW(dlg, L"确定要退出登录吗？这将删除保存在本机的登录信息。", ctx->config->title.c_str(),
                    MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) {
        return;
    }
    ctx->isLogout = true;
    const AccountDialogConfig* cfg = ctx->config;
    StartWork(ctx, [cfg]() {
        if (cfg->logout) cfg->logout();
        return std::wstring(L"已退出登录。");
    });
}

INT_PTR CALLBACK DialogProc(HWND dlg, UINT msg, WPARAM wParam, LPARAM lParam) {
    Context* ctx = reinterpret_cast<Context*>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<Context*>(lParam);
        SetWindowLongPtrW(dlg, DWLP_USER, lParam);
        ctx->hwnd = dlg;
        SetDlgItemTextW(dlg, IDC_ACCOUNT, ctx->config->prefillAccount.c_str());
        ApplyState(ctx);
        SetForegroundWindow(dlg);
        return FALSE;  // 焦点已自行设置
    }
    case WM_COMMAND:
        if (!ctx) break;
        switch (LOWORD(wParam)) {
        case IDC_LOGIN:
            if (!ctx->busy && !ctx->loggedIn) OnLogin(ctx);
            return TRUE;
        case IDC_LOGOUT:
            if (!ctx->busy && ctx->loggedIn) OnLogout(ctx);
            return TRUE;
        case IDCANCEL:
            if (!ctx->busy) EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        if (ctx && !ctx->busy) EndDialog(dlg, IDCANCEL);
        return TRUE;
    case WM_APP_DONE: {
        std::unique_ptr<WorkResult> result(reinterpret_cast<WorkResult*>(lParam));
        if (ctx && ctx->worker.joinable()) ctx->worker.join();
        if (!ctx || !result) return TRUE;
        bool wasLogout = ctx->isLogout;
        ctx->busy = false;
        if (result->ok) {
            MessageBoxW(dlg, result->message.c_str(), ctx->config->title.c_str(), MB_OK | MB_ICONINFORMATION);
            EndDialog(dlg, IDOK);
        } else {
            ApplyState(ctx);
            SetBusy(ctx, false);
            std::wstring text = (wasLogout ? L"退出登录失败：" : L"登录失败：") + result->message;
            MessageBoxW(dlg, text.c_str(), ctx->config->title.c_str(), MB_OK | MB_ICONERROR);
            if (!ctx->loggedIn) SetFocus(GetDlgItem(dlg, IDC_PASSWORD));
        }
        return TRUE;
    }
    }
    return FALSE;
}

}  // namespace

void ShowAccountDialog(const AccountDialogConfig& config) {
    TemplateBuilder tb;
    tb.Begin(config.title, 270, 150);
    tb.AddItem(kAtomStatic, SS_LEFT, 0, 8, 8, 254, 24, IDC_STATUS, L"");
    tb.AddItem(kAtomStatic, SS_LEFT, 0, 8, 40, 64, 10, IDC_ACCOUNT_LABEL, config.accountLabel);
    tb.AddItem(kAtomEdit, ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 76, 38, 186, 14, IDC_ACCOUNT, L"");
    tb.AddItem(kAtomStatic, SS_LEFT, 0, 8, 60, 64, 10, IDC_PASSWORD_LABEL, config.passwordLabel);
    tb.AddItem(kAtomEdit, ES_AUTOHSCROLL | ES_PASSWORD | WS_TABSTOP, WS_EX_CLIENTEDGE, 76, 58, 186, 14, IDC_PASSWORD, L"");
    tb.AddItem(kAtomStatic, SS_LEFT, 0, 8, 80, 254, 42, IDC_NOTE, config.note);
    tb.AddItem(kAtomButton, BS_DEFPUSHBUTTON | WS_TABSTOP, 0, 118, 130, 72, 14, IDC_LOGIN, L"登录(&L)");
    tb.AddItem(kAtomButton, BS_PUSHBUTTON | WS_TABSTOP, 0, 118, 130, 72, 14, IDC_LOGOUT, L"退出登录(&O)");
    tb.AddItem(kAtomButton, BS_PUSHBUTTON | WS_TABSTOP, 0, 196, 130, 66, 14, IDCANCEL, L"关闭(&C)");
    const DLGTEMPLATE* tmpl = tb.Finish();

    Context ctx;
    ctx.config = &config;
    INT_PTR rc = DialogBoxIndirectParamW(static_cast<HINSTANCE>(ThisModuleHandle()), tmpl, nullptr, DialogProc,
                                         reinterpret_cast<LPARAM>(&ctx));
    if (ctx.worker.joinable()) ctx.worker.join();
    if (rc == -1) throw PluginError(kInternal, L"无法创建设置窗口。");
}

}  // namespace boy
