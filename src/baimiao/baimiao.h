// 白描网页版（web.baimiaoapp.com）客户端：登录、文字识别、公式识别。
// 协议移植自 visAware 的 _baimiaoWeb.py。这是白描未公开的网页接口，可能随时变化。
#pragma once

#include <string>

#include <nlohmann/json.hpp>

#include "util.h"

namespace boy::baimiao {

bool HasStoredLogin();
// 读取本地缓存的账号信息（不联网）；未登录返回 false。vip 为 -1 表示未知。
bool GetStoredAccount(std::wstring* label, int* vip);
std::wstring MembershipName(int vip);  // 未知返回空字符串

// 用邮箱或手机号登录并保存会话（只保存令牌与设备标识，不保存密码）。
void Login(const std::wstring& account, const std::wstring& password);
// 清除本地登录，并尽力通知服务端注销（同步执行，失败不影响本地清除）。
void Logout();

// 识别一张 PNG 图片，返回已归一化的结果：
//   RecognizeImage  → 含 words_result 的结构
//   RecognizeFormula → 含 latex 或 region 的结构
nlohmann::json RecognizeImage(const void* png, size_t size);
nlohmann::json RecognizeFormula(const void* png, size_t size);

}  // namespace boy::baimiao
