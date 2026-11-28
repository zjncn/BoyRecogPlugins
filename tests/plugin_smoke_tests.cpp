// 冒烟测试：像读屏一样加载插件 DLL，检查导出表、版本资源和引擎列表是否符合《保益识别插件开发说明》。
// 不联网、不读写用户配置。
//
// 用法：plugin_smoke_tests <dll路径> <期望的ProductName> <是否应导出图片描述 1/0> <是否应导出OCR 1/0>

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "boyrecog.h"
#include "test_framework.h"

using namespace boy;

static std::string Narrow(const std::wstring& s) { return WideToUtf8(s); }

static bool ReadVersionString(const std::wstring& path, const wchar_t* name, std::wstring* value) {
    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (!size) return false;
    std::vector<char> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return false;
    struct LangCodePage {
        WORD language;
        WORD codePage;
    }* translations = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<LPVOID*>(&translations), &length) ||
        length < sizeof(LangCodePage)) {
        return false;
    }
    wchar_t block[128];
    swprintf_s(block, L"\\StringFileInfo\\%04x%04x\\%s", translations[0].language, translations[0].codePage, name);
    wchar_t* text = nullptr;
    UINT textLength = 0;
    if (!VerQueryValueW(data.data(), block, reinterpret_cast<LPVOID*>(&text), &textLength) || !text) return false;
    *value = text;
    return true;
}

struct EngineCollector {
    std::vector<std::wstring> names;
    std::vector<BoyRecogCapabilities> caps;
};

static void __cdecl OnEngines(const BoyRecogEngineInfo* engines, size_t count, void* userData) {
    auto* c = static_cast<EngineCollector*>(userData);
    for (size_t i = 0; i < count; ++i) {
        c->names.push_back(engines[i].name ? engines[i].name : L"");
        c->caps.push_back(engines[i].capabilities);
    }
}

static void __cdecl IgnoreText(const wchar_t*, void*) {}
static void __cdecl IgnoreDescription(const wchar_t*, const wchar_t*, bool, void*) {}

template <typename T>
static T Export(HMODULE module, const char* name) {
    return reinterpret_cast<T>(GetProcAddress(module, name));
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 5) {
        std::printf("用法: plugin_smoke_tests <dll> <ProductName> <describe 1/0> <ocr 1/0>\n");
        return 2;
    }
    const std::wstring dllPath = argv[1];
    const std::wstring expectedProduct = argv[2];
    const bool expectDescribe = _wtoi(argv[3]) != 0;
    const bool expectOcr = _wtoi(argv[4]) != 0;

    // 文件名必须以 BoyRecog 开头，读屏只会扫描 BoyRecog*.dll。
    size_t slash = dllPath.find_last_of(L"\\/");
    std::wstring fileName = slash == std::wstring::npos ? dllPath : dllPath.substr(slash + 1);
    CHECK(fileName.rfind(L"BoyRecog", 0) == 0);

    // 版本资源：ProductName / ProductVersion 都不能为空。
    std::wstring product, version;
    CHECK(ReadVersionString(dllPath, L"ProductName", &product));
    CHECK(ReadVersionString(dllPath, L"ProductVersion", &version));
    CHECK_EQ_W(product, expectedProduct);
    CHECK(!version.empty());

    HMODULE module = LoadLibraryW(dllPath.c_str());
    if (!module) {
        std::printf("无法加载 %s（错误 %lu）。32 位 DLL 需要由 32 位测试程序加载。\n", Narrow(dllPath).c_str(),
                    GetLastError());
        return 1;
    }

    auto init = Export<int(__cdecl*)()>(module, "BoyRecogInit");
    auto uninit = Export<int(__cdecl*)()>(module, "BoyRecogUninit");
    auto getEngines = Export<int(__cdecl*)(BoyRecogEngineListCallback, void*)>(module, "BoyRecogGetEngineList");
    CHECK(init && uninit && getEngines);

    auto ocrText = Export<decltype(&BoyRecogOcrText)>(module, "BoyRecogOcrText");
    auto ocrItems = Export<decltype(&BoyRecogOcrItems)>(module, "BoyRecogOcrItems");
    auto describe = Export<decltype(&BoyRecogDescribeImage)>(module, "BoyRecogDescribeImage");
    auto chat = Export<decltype(&BoyRecogImageChat)>(module, "BoyRecogImageChat");
    auto settings = Export<decltype(&BoyRecogSettings)>(module, "BoyRecogSettings");
    CHECK(settings != nullptr);
    CHECK((describe != nullptr) == expectDescribe);
    CHECK((chat != nullptr) == expectDescribe);
    CHECK((ocrText != nullptr) == expectOcr);
    CHECK((ocrItems != nullptr) == expectOcr);

    if (init && uninit && getEngines) {
        // 初始化前不应允许调用引擎列表。
        EngineCollector early;
        CHECK(getEngines(OnEngines, &early) != 0);

        CHECK(init() == 0);

        EngineCollector engines;
        CHECK(getEngines(OnEngines, &engines) == 0);
        CHECK(!engines.names.empty());

        const BoyRecogCapabilities kReserved = 8 | 16 | 128 | 256 | 2048 | 4096;
        for (size_t i = 0; i < engines.names.size(); ++i) {
            const std::wstring& name = engines.names[i];
            BoyRecogCapabilities caps = engines.caps[i];
            std::printf("引擎 %s  能力 %llu\n", Narrow(name).c_str(), static_cast<unsigned long long>(caps));
            CHECK(!name.empty());
            for (size_t j = 0; j < i; ++j) CHECK(engines.names[j] != name);  // 名称唯一
            CHECK((caps & (1ULL | 512ULL | 1024ULL | 8192ULL)) != 0);        // 至少一个基础能力
            CHECK((caps & kReserved) == 0);
            if (caps & (2ULL | 4ULL | 32ULL)) CHECK((caps & 1ULL) != 0);      // 依赖 OCR
            if (caps & 64ULL) CHECK((caps & 32ULL) != 0);                      // 依赖位置
            if (caps & 1ULL) CHECK(ocrText != nullptr);
            if (caps & 32ULL) CHECK(ocrItems != nullptr);
            if (caps & (512ULL | 1024ULL)) CHECK(describe != nullptr);

            // 参数检查：非法输入必须返回非零且不崩溃。
            if (ocrText) {
                CHECK(ocrText(name.c_str(), nullptr, 0, IgnoreText, nullptr) != 0);
                CHECK(ocrText(L"不存在的引擎", "x", 1, IgnoreText, nullptr) != 0);
                CHECK(ocrText(name.c_str(), "x", 1, nullptr, nullptr) != 0);
            }
            if (describe) {
                CHECK(describe(name.c_str(), nullptr, 0, BOY_RECOG_DESCRIPTION_DETAILED, IgnoreDescription, nullptr) != 0);
                CHECK(describe(name.c_str(), "x", 1, 7, IgnoreDescription, nullptr) != 0);
            }
        }
        if (settings) CHECK(settings(L"不存在的引擎") != 0);

        CHECK(uninit() == 0);
        // 卸载后接口应拒绝调用。
        EngineCollector late;
        CHECK(getEngines(OnEngines, &late) != 0);
    }

    FreeLibrary(module);
    return testing::Finish("plugin_smoke_tests");
}
