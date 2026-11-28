// 对话框探针（本地使用，不加入 ctest）：加载插件 DLL，在后台线程打开 BoyRecogSettings，
// 从主线程找到窗口、枚举控件（类名/文字/可见/可用/Tab 停靠），再发送 WM_CLOSE，检查返回值。
//
// 用法：dialog_probe <dll> <引擎名> <窗口标题>
// 配置目录固定指向临时目录，不会碰真实的“文档”目录。

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "boyrecog.h"
#include "util.h"

using namespace boy;

static void Print(const std::wstring& line) {
    std::string utf8 = WideToUtf8(line) + "\n";
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}

static BOOL CALLBACK EnumChild(HWND hwnd, LPARAM) {
    wchar_t cls[64] = {}, text[512] = {};
    GetClassNameW(hwnd, cls, 64);
    GetWindowTextW(hwnd, text, 512);
    LONG style = GetWindowLongW(hwnd, GWL_STYLE);
    Print(std::wstring(L"  id=") + std::to_wstring(GetDlgCtrlID(hwnd)) + L" 类=" + cls + L" 可见=" +
          ((style & WS_VISIBLE) ? L"是" : L"否") + L" 可用=" + (IsWindowEnabled(hwnd) ? L"是" : L"否") + L" Tab=" +
          ((style & WS_TABSTOP) ? L"是" : L"否") + L" 文字=「" + text + L"」");
    return TRUE;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) {
        Print(L"用法: dialog_probe <dll> <引擎名> <窗口标题>");
        return 2;
    }
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    std::wstring configDir = std::wstring(temp) + L"BoyRecogDialogProbe";
    SetEnvironmentVariableW(L"BOYRECOG_CONFIG_DIR", configDir.c_str());

    HMODULE module = LoadLibraryW(argv[1]);
    if (!module) {
        Print(L"无法加载 DLL");
        return 1;
    }
    auto init = reinterpret_cast<int(__cdecl*)()>(GetProcAddress(module, "BoyRecogInit"));
    auto uninit = reinterpret_cast<int(__cdecl*)()>(GetProcAddress(module, "BoyRecogUninit"));
    auto settings = reinterpret_cast<int(__cdecl*)(const wchar_t*)>(GetProcAddress(module, "BoyRecogSettings"));
    if (!init || !uninit || !settings || init() != 0) {
        Print(L"导出缺失或初始化失败");
        return 1;
    }

    std::atomic<int> result{-12345};
    std::thread worker([&]() { result = settings(argv[2]); });

    HWND dialog = nullptr;
    for (int i = 0; i < 100 && !dialog; ++i) {
        dialog = FindWindowW(nullptr, argv[3]);
        if (!dialog) Sleep(50);
    }
    int failures = 0;
    if (!dialog) {
        Print(L"[失败] 5 秒内没有找到标题为「" + std::wstring(argv[3]) + L"」的窗口");
        ++failures;
    } else {
        Sleep(500);  // 等对话框完成 WM_INITDIALOG，否则子控件可能还没建完
        Print(L"[找到窗口] 标题=「" + std::wstring(argv[3]) + L"」，控件如下（按 Z 序）：");
        EnumChildWindows(dialog, EnumChild, 0);
        PostMessageW(dialog, WM_CLOSE, 0, 0);
    }
    worker.join();
    Print(L"BoyRecogSettings 返回值 = " + std::to_wstring(result.load()));
    if (result != 0) ++failures;
    uninit();
    FreeLibrary(module);
    Print(failures ? L"dialog_probe: 失败" : L"dialog_probe: 通过");
    return failures ? 1 : 0;
}
