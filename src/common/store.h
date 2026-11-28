// 配置目录与 DPAPI 加密存储。
//
// 按《保益识别插件开发说明》1.2 节：用户配置必须保存到
//   <文档目录>\BoyPcReader\plugins\Recognition\<插件目录名>\
// 其中 <插件目录名> 是主 DLL 所在文件夹的名称（而不是 DLL 文件名或产品名）。
#pragma once

#include <string>

#include "util.h"

namespace boy {

// 本 DLL 所在文件夹的名称。
std::wstring PluginDirName();

// 本 DLL 的模块句柄（HINSTANCE）。
void* ThisModuleHandle();

// 当前用户配置目录（已用 SHGetKnownFolderPath 解析真实文档目录，并确保目录存在）。
std::wstring ConfigDir();

// 读取并用 DPAPI 解密；文件不存在返回 false；损坏或无法解密时抛出 PluginError。
bool ReadProtectedFile(const std::wstring& fileName, const std::wstring& entropy, std::string* plain);

// 用 DPAPI（当前 Windows 用户）加密后原子写入。
void WriteProtectedFile(const std::wstring& fileName, const std::wstring& entropy, const std::string& plain);

void DeleteConfigFile(const std::wstring& fileName);

}  // namespace boy
