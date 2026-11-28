// 白描识别结果的解析与排版（纯函数，无网络依赖，便于单元测试）。
// 移植自 visAware 的 _baimiaoWeb.py（结果归一化、按行分组、CJK 合并）。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "util.h"

namespace boy::baimiao {

struct Word {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    std::wstring text;
};
using Line = std::vector<Word>;

struct ParsedResult {
    std::vector<Line> lines;                         // 按视觉行（或竖排列）分组后的文字
    std::vector<std::wstring> textInServiceOrder;    // 服务返回顺序的全部非空文字
    bool hasUnpositionedText = false;                // 存在没有可用坐标的文字
};

// 一个结果条目：对应一行文字及其在原图上的位置（右、下不含）。
struct TextItem {
    std::wstring text;
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
};

// 把不同引擎（plus / yield / xfs / 其它）的返回统一为含 words_result 的结构；无法识别时抛出 PluginError。
nlohmann::json NormalizeOcrResult(const std::string& engine, const nlohmann::json& result);
// 公式识别：返回含 latex 或 region 的结构。
nlohmann::json NormalizeFormulaResult(const std::string& engine, const nlohmann::json& result);

ParsedResult ParseLineResult(const nlohmann::json& apiResult);

// 纯文本 OCR 结果。
std::wstring ExtractText(const nlohmann::json& apiResult);
// 公式识别结果：LaTeX 以 $...$ 包裹，其余文字原样输出。
std::wstring ExtractFormulaMarkdown(const nlohmann::json& apiResult);

// 结构化 OCR 条目。没有坐标时每条文字使用整张图片作为位置。
std::vector<TextItem> ToTextItems(const nlohmann::json& apiResult, uint32_t imageWidth, uint32_t imageHeight);

}  // namespace boy::baimiao
