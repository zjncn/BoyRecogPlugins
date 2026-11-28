#include "baimiao_result.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <optional>

using nlohmann::json;

namespace boy::baimiao {

namespace {

constexpr double kMaxFragmentGapFactor = 2.0;
const wchar_t kFormulaMarkerBegin[] = L"ifly-latex-begin";
const wchar_t kFormulaMarkerEnd[] = L"ifly-latex-end";

[[noreturn]] void ThrowInvalidOcrResponse() {
    throw PluginError(kApi, L"白描返回了无效的识别结果。");
}

bool IsTruthy(const json& j) {
    if (j.is_null()) return false;
    if (j.is_boolean()) return j.get<bool>();
    if (j.is_number_integer()) return j.get<int64_t>() != 0;
    if (j.is_number_float()) return j.get<double>() != 0.0;
    if (j.is_string()) return !j.get_ref<const std::string&>().empty();
    if (j.is_array() || j.is_object()) return !j.empty();
    return true;
}

// 对应 Python 的 str(x or "")。
std::string TextOf(const json& v) {
    if (!IsTruthy(v)) return std::string();
    if (v.is_string()) return v.get<std::string>();
    return v.dump(-1, ' ', false, json::error_handler_t::replace);
}

const json* Get(const json& obj, const char* key) {
    if (!obj.is_object()) return nullptr;
    auto it = obj.find(key);
    return it == obj.end() ? nullptr : &*it;
}

bool CodeIsZeroOrMissing(const json* code) {
    if (!code || code->is_null()) return true;
    if (code->is_number()) return code->get<double>() == 0.0;
    if (code->is_string()) return code->get<std::string>() == "0";
    return false;
}

std::optional<double> ToDouble(const json& v) {
    try {
        if (v.is_number()) {
            double d = v.get<double>();
            if (std::isfinite(d)) return d;
            return std::nullopt;
        }
        if (v.is_string()) {
            size_t pos = 0;
            double d = std::stod(v.get<std::string>(), &pos);
            if (std::isfinite(d)) return d;
        }
    } catch (...) {
    }
    return std::nullopt;
}

std::optional<int> ToInteger(const json& v) {
    std::optional<double> d = ToDouble(v);
    if (!d || std::fabs(*d) > 2e9) return std::nullopt;
    return static_cast<int>(*d);  // 向零取整，与 int(float(x)) 一致
}

// 构造白描 words_result 的一项；坐标不足 8 个或无法解析时只保留文字。
json WordFromCoordinates(const json& text, const json* coordinateValues) {
    json word = {{"words", TextOf(text)}};
    if (!coordinateValues || !coordinateValues->is_array() || coordinateValues->size() != 8) return word;
    double c[8];
    for (size_t i = 0; i < 8; ++i) {
        std::optional<double> d = ToDouble((*coordinateValues)[i]);
        if (!d) return word;
        c[i] = *d;
    }
    double width = std::hypot(c[2] - c[0], c[3] - c[1]);
    double height = std::hypot(c[6] - c[0], c[7] - c[1]);
    if (!std::isfinite(width) || !std::isfinite(height)) return word;
    json vertices = json::array();
    for (int i = 0; i < 8; i += 2) vertices.push_back({{"x", c[i]}, {"y", c[i + 1]}});
    word["location"] = {{"left", c[0]}, {"top", c[1]}, {"width", width}, {"height", height}};
    word["vertexes_location"] = vertices;
    return word;
}

json NormalizeYieldResult(const json& result) {
    const json* providerResult = Get(result, "Result");
    const json* regions = providerResult ? Get(*providerResult, "regions") : nullptr;
    if (!regions || !regions->is_array()) ThrowInvalidOcrResponse();
    json words = json::array();
    for (const json& region : *regions) {
        const json* lines = Get(region, "lines");
        if (!lines || !lines->is_array()) ThrowInvalidOcrResponse();
        for (const json& line : *lines) {
            if (!line.is_object()) ThrowInvalidOcrResponse();
            json coordinates;
            const json* boundingBox = Get(line, "boundingBox");
            const json* coordinatePtr = nullptr;
            if (boundingBox && boundingBox->is_string()) {
                coordinates = json::array();
                std::string s = boundingBox->get<std::string>();
                size_t start = 0;
                for (;;) {
                    size_t comma = s.find(',', start);
                    coordinates.push_back(s.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                    if (comma == std::string::npos) break;
                    start = comma + 1;
                }
                coordinatePtr = &coordinates;
            }
            const json* text = Get(line, "text");
            words.push_back(WordFromCoordinates(text ? *text : json(), coordinatePtr));
        }
    }
    return {{"words_result", words}};
}

[[noreturn]] void ThrowTaskFailure(const json& result, const json* code) {
    const json* msg = Get(result, "msg");
    const json* message = Get(result, "message");
    std::wstring text = L"白描 OCR 任务失败。";
    if (msg && IsTruthy(*msg)) {
        text = Utf8ToWide(TextOf(*msg));
    } else if (message && IsTruthy(*message)) {
        text = Utf8ToWide(TextOf(*message));
    }
    if (code && code->is_number_integer()) throw PluginError(kApi, text, code->get<int>());
    throw PluginError(kApi, text);
}

json NormalizeXfsResult(const json& result) {
    const json* code = Get(result, "code");
    if (!CodeIsZeroOrMissing(code)) ThrowTaskFailure(result, code);
    const json* providerResult = Get(result, "data");
    const json* lines = providerResult ? Get(*providerResult, "lines") : nullptr;
    if (!lines || !lines->is_array()) ThrowInvalidOcrResponse();
    for (const json& line : *lines) {
        if (!line.is_object()) ThrowInvalidOcrResponse();
    }
    json words = json::array();
    for (const json& line : *lines) {
        const json* text = Get(line, "text");
        words.push_back(WordFromCoordinates(text ? *text : json(), Get(line, "position")));
    }
    return {{"words_result", words}};
}

// ----------------------------------------------------------------- 文字分类

uint32_t LastCodePoint(const std::wstring& s) {
    if (s.empty()) return 0;
    wchar_t last = s.back();
    if (last >= 0xDC00 && last <= 0xDFFF && s.size() >= 2) {
        wchar_t high = s[s.size() - 2];
        if (high >= 0xD800 && high <= 0xDBFF) {
            return 0x10000 + ((static_cast<uint32_t>(high) - 0xD800) << 10) + (static_cast<uint32_t>(last) - 0xDC00);
        }
    }
    return last;
}

uint32_t FirstCodePoint(const std::wstring& s) {
    if (s.empty()) return 0;
    wchar_t first = s.front();
    if (first >= 0xD800 && first <= 0xDBFF && s.size() >= 2) {
        wchar_t low = s[1];
        if (low >= 0xDC00 && low <= 0xDFFF) {
            return 0x10000 + ((static_cast<uint32_t>(first) - 0xD800) << 10) + (static_cast<uint32_t>(low) - 0xDC00);
        }
    }
    return first;
}

bool InRange(uint32_t c, uint32_t lo, uint32_t hi) { return c >= lo && c <= hi; }

bool IsAsciiPunct(uint32_t c) {
    // Unicode 类别 P* 中的 ASCII 字符（不含 $ + < = > ^ ` | ~ 这些符号类）。
    switch (c) {
    case '!': case '"': case '#': case '%': case '&': case '\'': case '(': case ')': case '*': case ',':
    case '-': case '.': case '/': case ':': case ';': case '?': case '@': case '[': case '\\': case ']':
    case '_': case '{': case '}':
        return true;
    }
    return false;
}

bool IsPunct(uint32_t c) {
    if (c < 0x80) return IsAsciiPunct(c);
    if (c > 0xFFFF) return false;
    WORD type = 0;
    wchar_t ch = static_cast<wchar_t>(c);
    if (GetStringTypeW(CT_CTYPE1, &ch, 1, &type)) return (type & C1_PUNCT) != 0;
    return false;
}

// 开括号 / 开引号（Ps、Pi）。
bool IsOpeningPunct(uint32_t c) {
    switch (c) {
    case '(': case '[': case '{':
    case 0xAB: case 0x2018: case 0x201A: case 0x201B: case 0x201C: case 0x201E: case 0x201F: case 0x2039:
    case 0x3008: case 0x300A: case 0x300C: case 0x300E: case 0x3010: case 0x3014: case 0x3016: case 0x3018:
    case 0x301A: case 0x301D:
    case 0xFF08: case 0xFF3B: case 0xFF5B: case 0xFF5F: case 0xFF62:
        return true;
    }
    return false;
}

// 中日韩文字及全角标点：与相邻文字之间不需要空格。
bool IsUnspacedCharacter(uint32_t c) {
    if (InRange(c, 0x2E80, 0x2FDF)) return true;                         // CJK 部首
    if (InRange(c, 0x3040, 0x30FF)) return true;                         // 平假名、片假名
    if (InRange(c, 0x3100, 0x312F) || InRange(c, 0x31A0, 0x31BF)) return true;  // 注音
    if (InRange(c, 0x31C0, 0x31FF)) return true;                         // CJK 笔画、片假名扩展
    if (InRange(c, 0x3400, 0x4DBF) || InRange(c, 0x4E00, 0x9FFF)) return true;   // CJK 统一表意文字
    if (InRange(c, 0xF900, 0xFAFF)) return true;                         // CJK 兼容表意文字
    if (InRange(c, 0x20000, 0x2FA1F) || InRange(c, 0x30000, 0x323AF)) return true;  // 扩展区
    // 宽度为 F/W 的标点。
    if (InRange(c, 0x3001, 0x3003) || InRange(c, 0x3008, 0x3011) || InRange(c, 0x3014, 0x301F) || c == 0x3030 ||
        c == 0x303D || c == 0x30FB) {
        return true;
    }
    if (InRange(c, 0xFE10, 0xFE19) || InRange(c, 0xFE30, 0xFE52) || InRange(c, 0xFE54, 0xFE61)) return true;
    if (InRange(c, 0xFF01, 0xFF03) || InRange(c, 0xFF05, 0xFF0A) || InRange(c, 0xFF0C, 0xFF0F) ||
        InRange(c, 0xFF1A, 0xFF1B) || InRange(c, 0xFF1F, 0xFF20) || InRange(c, 0xFF3B, 0xFF3D) || c == 0xFF3F ||
        c == 0xFF5B || c == 0xFF5D || InRange(c, 0xFF5F, 0xFF60)) {
        return true;
    }
    return false;
}

bool RequiresSpace(const std::wstring& leftText, const std::wstring& rightText) {
    uint32_t left = LastCodePoint(leftText);
    uint32_t right = FirstCodePoint(rightText);
    return !(IsUnspacedCharacter(left) || IsUnspacedCharacter(right) || IsPunct(right) ||
             IsOpeningPunct(left) || left == '\'' || left == '/' || left == '-');
}

// ----------------------------------------------------------------- 行/列分组

bool BelongsToVisualLine(const Word& word, const Line& line) {
    double n = static_cast<double>(line.size());
    double lineTop = 0, lineBottom = 0;
    int lineLeft = line[0].x, lineRight = line[0].x + line[0].width;
    for (const Word& item : line) {
        lineTop += item.y;
        lineBottom += item.y + item.height;
        lineLeft = std::min(lineLeft, item.x);
        lineRight = std::max(lineRight, item.x + item.width);
    }
    lineTop /= n;
    lineBottom /= n;
    double wordBottom = word.y + word.height;
    double overlap = std::min(wordBottom, lineBottom) - std::max<double>(word.y, lineTop);
    double horizontalGap = std::max({static_cast<double>(lineLeft - word.x - word.width),
                                     static_cast<double>(word.x - lineRight), 0.0});
    return overlap * 2 >= std::min<double>(word.height, lineBottom - lineTop) &&
           horizontalGap <= std::max<double>(word.height, lineBottom - lineTop) * kMaxFragmentGapFactor;
}

bool BelongsToVisualColumn(const Word& word, const Line& column) {
    double n = static_cast<double>(column.size());
    double columnLeft = 0, columnRight = 0;
    int columnTop = column[0].y, columnBottom = column[0].y + column[0].height;
    for (const Word& item : column) {
        columnLeft += item.x;
        columnRight += item.x + item.width;
        columnTop = std::min(columnTop, item.y);
        columnBottom = std::max(columnBottom, item.y + item.height);
    }
    columnLeft /= n;
    columnRight /= n;
    double wordRight = word.x + word.width;
    double overlap = std::min(wordRight, columnRight) - std::max<double>(word.x, columnLeft);
    double verticalGap = std::max({static_cast<double>(columnTop - word.y - word.height),
                                   static_cast<double>(word.y - columnBottom), 0.0});
    return overlap * 2 >= std::min<double>(word.width, columnRight - columnLeft) &&
           verticalGap <= std::max<double>(word.width, columnRight - columnLeft) * kMaxFragmentGapFactor;
}

bool HasUnspaced(const std::wstring& text) {
    for (size_t i = 0; i < text.size();) {
        uint32_t cp = text[i];
        size_t step = 1;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<uint32_t>(text[i + 1]) - 0xDC00);
            step = 2;
        }
        if (IsUnspacedCharacter(cp)) return true;
        i += step;
    }
    return false;
}

bool LooksLikeVerticalCjkLayout(const std::vector<Word>& words) {
    if (words.size() < 2) return false;
    for (const Word& w : words) {
        if (w.height < w.width) return false;
    }
    bool anyUnspaced = false;
    for (const Word& w : words) {
        if (HasUnspaced(w.text)) {
            anyUnspaced = true;
            break;
        }
    }
    if (!anyUnspaced) return false;
    int vertical = 0, horizontal = 0;
    for (size_t i = 0; i + 1 < words.size(); ++i) {
        Line left = {words[i]};
        if (BelongsToVisualColumn(words[i + 1], left)) ++vertical;
        if (BelongsToVisualLine(words[i + 1], left)) ++horizontal;
    }
    if (vertical > 0 && vertical >= horizontal) return true;
    for (const Word& w : words) {
        if (!(w.height > w.width * 2)) return false;
    }
    return true;
}

Line MergeUnspacedWords(const Line& words) {
    Line merged;
    for (const Word& word : words) {
        if (merged.empty() || RequiresSpace(merged.back().text, word.text)) {
            merged.push_back(word);
            continue;
        }
        Word& previous = merged.back();
        int left = std::min(previous.x, word.x);
        int top = std::min(previous.y, word.y);
        int right = std::max(previous.x + previous.width, word.x + word.width);
        int bottom = std::max(previous.y + previous.height, word.y + word.height);
        previous.text += word.text;
        previous.x = left;
        previous.y = top;
        previous.width = right - left;
        previous.height = bottom - top;
    }
    return merged;
}

std::vector<Line> GroupWordsIntoColumns(const std::vector<Word>& words) {
    std::vector<Line> columns;
    for (const Word& word : words) {
        if (!columns.empty() && BelongsToVisualColumn(word, columns.back())) {
            columns.back().push_back(word);
        } else {
            columns.push_back({word});
        }
    }
    auto centerX = [](const Line& column) {
        double sum = 0;
        for (const Word& w : column) sum += w.x + w.width / 2.0;
        return sum / static_cast<double>(column.size());
    };
    std::stable_sort(columns.begin(), columns.end(),
                     [&](const Line& a, const Line& b) { return centerX(a) > centerX(b); });  // 竖排从右往左
    std::vector<Line> result;
    for (Line& column : columns) {
        std::stable_sort(column.begin(), column.end(), [](const Word& a, const Word& b) { return a.y < b.y; });
        result.push_back(MergeUnspacedWords(column));
    }
    return result;
}

std::vector<Line> GroupWordsIntoLines(const std::vector<Word>& words) {
    if (LooksLikeVerticalCjkLayout(words)) return GroupWordsIntoColumns(words);
    std::vector<Line> lines;
    for (const Word& word : words) {
        // 不相邻的条目可能属于另一栏，因此只与上一行比较，保留白描的阅读边界。
        if (!lines.empty() && BelongsToVisualLine(word, lines.back())) {
            lines.back().push_back(word);
        } else {
            lines.push_back({word});
        }
    }
    std::vector<Line> result;
    for (Line& line : lines) {
        std::stable_sort(line.begin(), line.end(), [](const Word& a, const Word& b) { return a.x < b.x; });
        result.push_back(MergeUnspacedWords(line));
    }
    return result;
}

// 从多边形顶点求外接矩形，返回 {left, top, width, height}。
bool LocationFromVertices(const json* vertices, int out[4]) {
    if (!vertices || !vertices->is_array() || vertices->size() < 3) return false;
    int minX = 0, minY = 0, maxX = 0, maxY = 0;
    bool first = true;
    for (const json& point : *vertices) {
        if (!point.is_object()) return false;
        const json* px = Get(point, "x");
        const json* py = Get(point, "y");
        if (!px || !py) return false;
        std::optional<int> x = ToInteger(*px), y = ToInteger(*py);
        if (!x || !y) return false;
        if (first) {
            minX = maxX = *x;
            minY = maxY = *y;
            first = false;
        } else {
            minX = std::min(minX, *x);
            maxX = std::max(maxX, *x);
            minY = std::min(minY, *y);
            maxY = std::max(maxY, *y);
        }
    }
    out[0] = minX;
    out[1] = minY;
    out[2] = maxX - minX;
    out[3] = maxY - minY;
    return true;
}

}  // namespace

// ---------------------------------------------------------------- 结果归一化

json NormalizeOcrResult(const std::string& engine, const json& result) {
    const json* words = Get(result, "words_result");
    if (words && words->is_array()) return result;
    json current = result;
    if (engine == "plus" && result.is_object() && result.contains("sid") && IsTruthy(result["sid"])) {
        const json* data = Get(result, "data");
        current = data ? *data : json();
    } else if (engine == "yield") {
        return NormalizeYieldResult(result);
    } else if (engine == "xfs") {
        return NormalizeXfsResult(result);
    }
    const json* inner = Get(current, "words_result");
    if (inner && inner->is_array()) return current;
    ThrowInvalidOcrResponse();
}

json NormalizeFormulaResult(const std::string& engine, const json& result) {
    json provider = result;
    if (engine == "plus" && result.is_object() && result.contains("sid") && IsTruthy(result["sid"])) {
        const json* data = Get(result, "data");
        provider = data ? *data : json();
    } else if (engine == "xfs") {
        const json* code = Get(result, "code");
        if (!CodeIsZeroOrMissing(code)) ThrowTaskFailure(result, code);
        const json* data = Get(result, "data");
        provider = data ? *data : json();
    }
    if (!provider.is_object()) ThrowInvalidOcrResponse();
    const json* latex = Get(provider, "latex");
    const json* region = Get(provider, "region");
    if (!(latex && latex->is_string()) && !(region && region->is_array())) ThrowInvalidOcrResponse();
    return provider;
}

// ------------------------------------------------------------------- 结果解析

ParsedResult ParseLineResult(const json& apiResult) {
    ParsedResult parsed;
    const json* wordsResult = Get(apiResult, "words_result");
    if (!wordsResult || !wordsResult->is_array()) return parsed;
    std::vector<Word> words;
    for (const json& item : *wordsResult) {
        if (!item.is_object()) continue;
        const json* wordsField = Get(item, "words");
        std::wstring text = TrimW(Utf8ToWide(wordsField ? TextOf(*wordsField) : std::string()));
        if (text.empty()) continue;
        parsed.textInServiceOrder.push_back(text);

        int loc[4] = {0, 0, 0, 0};
        const json* location = Get(item, "location");
        bool located = false;
        std::optional<int> left, top, width, height;
        if (location && location->is_object()) {
            auto field = [&](const char* name) -> std::optional<int> {
                const json* v = Get(*location, name);
                return v ? ToInteger(*v) : std::nullopt;
            };
            left = field("left");
            top = field("top");
            width = field("width");
            height = field("height");
            located = true;
        } else if (LocationFromVertices(Get(item, "vertexes_location"), loc)) {
            left = loc[0];
            top = loc[1];
            width = loc[2];
            height = loc[3];
            located = true;
        }
        if (!located || !left || !top || !width || !height || *width <= 0 || *height <= 0) {
            parsed.hasUnpositionedText = true;
            continue;
        }
        Word word;
        word.x = std::max(0, *left);
        word.y = std::max(0, *top);
        word.width = *width;
        word.height = *height;
        word.text = text;
        words.push_back(std::move(word));
    }
    parsed.lines = GroupWordsIntoLines(words);
    return parsed;
}

namespace {

std::wstring JoinLine(const Line& line) {
    std::wstring text;
    for (size_t i = 0; i < line.size(); ++i) {
        if (i) text += L' ';
        text += line[i].text;
    }
    return text;
}

}  // namespace

std::wstring ExtractText(const json& apiResult) {
    ParsedResult parsed = ParseLineResult(apiResult);
    std::wstring out;
    if (parsed.hasUnpositionedText) {
        for (size_t i = 0; i < parsed.textInServiceOrder.size(); ++i) {
            if (i) out += L'\n';
            out += parsed.textInServiceOrder[i];
        }
        return out;
    }
    for (size_t i = 0; i < parsed.lines.size(); ++i) {
        if (i) out += L'\n';
        out += JoinLine(parsed.lines[i]);
    }
    return out;
}

std::wstring ExtractFormulaMarkdown(const json& apiResult) {
    const json* latex = Get(apiResult, "latex");
    if (latex && latex->is_string()) {
        std::wstring text = TrimW(Utf8ToWide(latex->get<std::string>()));
        if (!text.empty()) return L"$" + text + L"$";
    }
    const json* regions = Get(apiResult, "region");
    if (!regions || !regions->is_array()) return L"";
    std::vector<std::wstring> paragraphs;
    for (const json& region : *regions) {
        if (!region.is_object()) continue;
        const json* type = Get(region, "type");
        if (!type || !type->is_string() || type->get<std::string>() != "text") continue;
        const json* recog = Get(region, "recog");
        const json* content = recog ? Get(*recog, "content") : nullptr;
        if (!content || !content->is_string()) continue;
        std::wstring text = Utf8ToWide(content->get<std::string>());
        auto replaceAll = [](std::wstring& s, const std::wstring& from, const std::wstring& to) {
            size_t pos = 0;
            while ((pos = s.find(from, pos)) != std::wstring::npos) {
                s.replace(pos, from.size(), to);
                pos += to.size();
            }
        };
        replaceAll(text, kFormulaMarkerBegin, L"$");
        replaceAll(text, kFormulaMarkerEnd, L"$");
        // 折叠连续空白。
        std::wstring collapsed;
        bool pendingSpace = false;
        for (wchar_t c : text) {
            if (IsSpaceW(c)) {
                pendingSpace = !collapsed.empty();
            } else {
                if (pendingSpace) collapsed += L' ';
                pendingSpace = false;
                collapsed += c;
            }
        }
        if (!collapsed.empty()) paragraphs.push_back(collapsed);
    }
    std::wstring out;
    for (size_t i = 0; i < paragraphs.size(); ++i) {
        if (i) out += L"\n\n";
        out += paragraphs[i];
    }
    return out;
}

std::vector<TextItem> ToTextItems(const json& apiResult, uint32_t imageWidth, uint32_t imageHeight) {
    ParsedResult parsed = ParseLineResult(apiResult);
    int w = static_cast<int>(std::max<uint32_t>(1, std::min<uint32_t>(imageWidth, 0x7fffffff)));
    int h = static_cast<int>(std::max<uint32_t>(1, std::min<uint32_t>(imageHeight, 0x7fffffff)));
    std::vector<TextItem> items;
    if (parsed.hasUnpositionedText) {
        // 没有可靠坐标：逐条返回文字，位置取整张图片。
        for (const std::wstring& text : parsed.textInServiceOrder) {
            items.push_back({text, 0, 0, w, h});
        }
        return items;
    }
    for (const Line& line : parsed.lines) {
        if (line.empty()) continue;
        int left = line[0].x, top = line[0].y, right = line[0].x + line[0].width, bottom = line[0].y + line[0].height;
        for (const Word& word : line) {
            left = std::min(left, word.x);
            top = std::min(top, word.y);
            right = std::max(right, word.x + word.width);
            bottom = std::max(bottom, word.y + word.height);
        }
        left = std::clamp(left, 0, w - 1);
        top = std::clamp(top, 0, h - 1);
        right = std::clamp(right, left + 1, w);
        bottom = std::clamp(bottom, top + 1, h);
        items.push_back({JoinLine(line), left, top, right, bottom});
    }
    return items;
}

}  // namespace boy::baimiao
