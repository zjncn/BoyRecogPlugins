#include "store.h"

#include <windows.h>
#include <dpapi.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <vector>

namespace boy {

void* ThisModuleHandle() {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&ThisModuleHandle), &module);
    return module;
}

std::wstring PluginDirName() {
    HMODULE module = static_cast<HMODULE>(ThisModuleHandle());
    std::vector<wchar_t> path(32768);
    DWORD n = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (n == 0 || n >= path.size()) return L"Plugin";
    std::wstring full(path.data(), n);
    size_t slash = full.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return full;
    std::wstring dir = full.substr(0, slash);
    size_t parent = dir.find_last_of(L"\\/");
    std::wstring name = (parent == std::wstring::npos) ? dir : dir.substr(parent + 1);
    return name.empty() ? L"Plugin" : name;
}

std::wstring ConfigDir() {
    std::wstring dir;
    // 仅供测试：设置 BOYRECOG_CONFIG_DIR 后改用该目录，避免污染真实的用户配置。
    wchar_t override[MAX_PATH] = {};
    DWORD overrideLength = GetEnvironmentVariableW(L"BOYRECOG_CONFIG_DIR", override, MAX_PATH);
    if (overrideLength > 0 && overrideLength < MAX_PATH) {
        wchar_t full[MAX_PATH] = {};
        DWORD fullLength = GetFullPathNameW(override, MAX_PATH, full, nullptr);  // SHCreateDirectoryEx 需要绝对路径
        dir = (fullLength > 0 && fullLength < MAX_PATH) ? full : override;
    } else {
        PWSTR documents = nullptr;
        HRESULT hr = SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, nullptr, &documents);
        if (FAILED(hr) || !documents) {
            if (documents) CoTaskMemFree(documents);
            throw PluginError(kInternal, L"无法获取“文档”目录。");
        }
        dir = documents;
        CoTaskMemFree(documents);
        dir += L"\\BoyPcReader\\plugins\\Recognition\\" + PluginDirName();
    }
    int rc = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    if (rc != ERROR_SUCCESS && rc != ERROR_ALREADY_EXISTS && rc != ERROR_FILE_EXISTS) {
        throw PluginError(kInternal, L"无法创建配置目录：" + dir);
    }
    return dir;
}

namespace {

DATA_BLOB MakeBlob(const void* data, size_t size) {
    DATA_BLOB blob;
    blob.cbData = static_cast<DWORD>(size);
    blob.pbData = const_cast<BYTE*>(static_cast<const BYTE*>(data));
    return blob;
}

}  // namespace

bool ReadProtectedFile(const std::wstring& fileName, const std::wstring& entropy, std::string* plain) {
    std::wstring path = ConfigDir() + L"\\" + fileName;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return false;
        throw PluginError(kInternal, L"无法读取已保存的登录信息。");
    }
    LARGE_INTEGER size = {};
    std::string cipher;
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20);
    if (ok) {
        cipher.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(file, &cipher[0], static_cast<DWORD>(cipher.size()), &read, nullptr) && read == cipher.size();
    }
    CloseHandle(file);
    if (!ok) throw PluginError(kInternal, L"已保存的登录信息已损坏，请重新登录。");

    DATA_BLOB in = MakeBlob(cipher.data(), cipher.size());
    DATA_BLOB ent = MakeBlob(entropy.data(), entropy.size() * sizeof(wchar_t));
    DATA_BLOB out = {};
    if (!CryptUnprotectData(&in, nullptr, &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        throw PluginError(kInternal, L"无法解密已保存的登录信息，请重新登录。");
    }
    plain->assign(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return true;
}

void WriteProtectedFile(const std::wstring& fileName, const std::wstring& entropy, const std::string& plain) {
    DATA_BLOB in = MakeBlob(plain.data(), plain.size());
    DATA_BLOB ent = MakeBlob(entropy.data(), entropy.size() * sizeof(wchar_t));
    DATA_BLOB out = {};
    if (!CryptProtectData(&in, L"BoyRecog", &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        throw PluginError(kInternal, L"无法加密登录信息。");
    }
    std::string cipher(reinterpret_cast<const char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);

    std::wstring dir = ConfigDir();
    std::wstring finalPath = dir + L"\\" + fileName;
    std::wstring tempPath = finalPath + L".tmp";
    HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw PluginError(kInternal, L"无法保存登录信息到配置目录。");
    DWORD written = 0;
    bool ok = WriteFile(file, cipher.data(), static_cast<DWORD>(cipher.size()), &written, nullptr) &&
              written == cipher.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok || !MoveFileExW(tempPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tempPath.c_str());
        throw PluginError(kInternal, L"无法保存登录信息到配置目录。");
    }
}

void DeleteConfigFile(const std::wstring& fileName) {
    try {
        DeleteFileW((ConfigDir() + L"\\" + fileName).c_str());
    } catch (const PluginError&) {
    }
}

}  // namespace boy
