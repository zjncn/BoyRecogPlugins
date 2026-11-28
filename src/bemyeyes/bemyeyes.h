// Be My AI（Be My Eyes）客户端：登录、图片描述、围绕同一张图片的追问。
// 协议移植自 visAware（https://github.com/cary-rowen/visAware）的 _beMyEyesClient.py。
#pragma once

#include <cstdint>
#include <string>

#include "util.h"

namespace boy::bemyeyes {

struct Account {
    std::string token;   // 登录令牌（DPAPI 加密保存）
    std::wstring label;  // 显示用名称，如 "张三 <a@b.com>"
};

// 读取已保存账号；没有保存或令牌已失效时返回 false（label 仍可能有值，用于预填邮箱）。
bool LoadAccount(Account* account);
std::wstring LoadAccountLabel();
void SaveAccount(const Account& account);  // 失败抛出 PluginError
void ClearAccount();                       // 保留 label、清除令牌

// 邮箱密码登录；成功返回令牌和显示名称（不保存）。
Account Login(const std::wstring& email, const std::wstring& password);

struct Description {
    std::wstring text;
    int64_t chatId = 0;
};

// 上传图片并等待 Be My AI 的描述。
Description DescribeImage(const std::string& token, const void* image, size_t size);

// 在已有聊天中追问并等待回答。
std::wstring AskQuestion(const std::string& token, int64_t chatId, const std::wstring& question);

// ---- 追问所需的“图片 + 首次回答 → 聊天”缓存（仅内存，进程内有效） ----
std::string MakeChatKey(const void* image, size_t size, const std::wstring& firstAnswer);
void RememberChat(const std::string& key, int64_t chatId);
// 取走可用的聊天并标记为占用；没有或正在使用时返回 false。
bool AcquireChat(const std::string& key, int64_t* chatId);
// keep=false 时丢弃该聊天（例如提问超时，之后可能迟到的回答会污染后续对话）。
void ReleaseChat(const std::string& key, bool keep);

}  // namespace boy::bemyeyes
