#include <nlohmann/json.hpp>

#include "baimiao_result.h"
#include "test_framework.h"

using nlohmann::json;
using namespace boy;
using namespace boy::baimiao;

static json MakeWord(const char* text, int left, int top, int width, int height) {
    return {{"words", text}, {"location", {{"left", left}, {"top", top}, {"width", width}, {"height", height}}}};
}

static void TestLatinLines() {
    json r = {{"words_result", {MakeWord("Hello", 10, 10, 50, 20), MakeWord("World", 70, 11, 50, 20),
                                MakeWord("Second line", 10, 50, 100, 20)}}};
    CHECK_EQ_W(ExtractText(r), L"Hello World\nSecond line");
    std::vector<TextItem> items = ToTextItems(r, 200, 100);
    CHECK(items.size() == 2);
    if (items.size() == 2) {
        CHECK_EQ_W(items[0].text, L"Hello World");
        CHECK(items[0].left == 10 && items[0].top == 10 && items[0].right == 120 && items[0].bottom == 31);
        CHECK(items[1].left == 10 && items[1].top == 50 && items[1].right == 110 && items[1].bottom == 70);
    }
}

static void TestCjkAndPunctuation() {
    json cjk = {{"words_result", {MakeWord("你好", 10, 10, 40, 20), MakeWord("世界", 52, 10, 40, 20)}}};
    CHECK_EQ_W(ExtractText(cjk), L"你好世界");

    json punct = {{"words_result", {MakeWord("Hello", 10, 10, 50, 20), MakeWord(",", 62, 10, 6, 20), MakeWord("world", 72, 10, 50, 20)}}};
    CHECK_EQ_W(ExtractText(punct), L"Hello, world");
}

static void TestVerticalLayout() {
    // 竖排：右边一列先读，再读左边一列。
    json r = {{"words_result", {MakeWord("甲乙丙", 100, 10, 20, 60), MakeWord("丁戊己", 60, 10, 20, 60)}}};
    CHECK_EQ_W(ExtractText(r), L"甲乙丙\n丁戊己");
}

static void TestUnpositionedText() {
    json r = {{"words_result", {json{{"words", "A"}}, MakeWord("B", 10, 10, 20, 10)}}};
    CHECK_EQ_W(ExtractText(r), L"A\nB");
    std::vector<TextItem> items = ToTextItems(r, 100, 50);
    CHECK(items.size() == 2);
    if (items.size() == 2) {
        CHECK(items[0].left == 0 && items[0].top == 0 && items[0].right == 100 && items[0].bottom == 50);
    }
}

static void TestBoxesClampedToImage() {
    json r = {{"words_result", {MakeWord("edge", 90, 40, 50, 30)}}};
    std::vector<TextItem> items = ToTextItems(r, 100, 50);
    CHECK(items.size() == 1);
    if (items.size() == 1) {
        CHECK(items[0].left == 90 && items[0].top == 40 && items[0].right == 100 && items[0].bottom == 50);
    }
}

static void TestNormalizeEngines() {
    json xfs = {{"code", 0},
                {"data", {{"lines", {{{"text", "abc"}, {"position", {10, 10, 60, 10, 60, 30, 10, 30}}}}}}}};
    json normalized = NormalizeOcrResult("xfs", xfs);
    CHECK_EQ_W(ExtractText(normalized), L"abc");
    std::vector<TextItem> items = ToTextItems(normalized, 100, 100);
    CHECK(items.size() == 1);
    if (items.size() == 1) CHECK(items[0].left == 10 && items[0].top == 10 && items[0].right == 60 && items[0].bottom == 30);

    json yield = {{"Result", {{"regions", {{{"lines", {{{"text", "xyz"}, {"boundingBox", "1,2,11,2,11,12,1,12"}}}}}}}}}};
    CHECK_EQ_W(ExtractText(NormalizeOcrResult("yield", yield)), L"xyz");

    json plus = {{"sid", "s1"}, {"data", {{"words_result", {MakeWord("plus", 1, 1, 30, 10)}}}}};
    CHECK_EQ_W(ExtractText(NormalizeOcrResult("plus", plus)), L"plus");

    json direct = {{"words_result", {MakeWord("direct", 1, 1, 30, 10)}}};
    CHECK_EQ_W(ExtractText(NormalizeOcrResult("anything", direct)), L"direct");
}

static void TestNormalizeErrors() {
    CHECK_THROWS(NormalizeOcrResult("foo", json{{"x", 1}}));
    CHECK_THROWS(NormalizeOcrResult("xfs", json{{"code", 5}, {"msg", "额度不足"}}));
    try {
        NormalizeOcrResult("xfs", json{{"code", 5}, {"msg", "额度不足"}});
    } catch (const PluginError& e) {
        CHECK_EQ_W(e.message(), L"额度不足");
        CHECK(e.hasServiceCode() && e.serviceCode() == 5);
    }
    CHECK_THROWS(NormalizeFormulaResult("other", json{{"x", 1}}));
}

static void TestFormula() {
    json latex = NormalizeFormulaResult("other", json{{"latex", "x^2"}});
    CHECK_EQ_W(ExtractFormulaMarkdown(latex), L"$x^2$");

    json region = {{"region",
                    {{{"type", "text"},
                      {"recog", {{"content", "设 ifly-latex-beginx+1ifly-latex-end   成立"}}}},
                     {{"type", "image"}, {"recog", {{"content", "忽略"}}}},
                     {{"type", "text"}, {"recog", {{"content", "第二段"}}}}}}};
    CHECK_EQ_W(ExtractFormulaMarkdown(NormalizeFormulaResult("other", region)), L"设 $x+1$ 成立\n\n第二段");

    json xfs = {{"code", 0}, {"data", {{"latex", "a+b"}}}};
    CHECK_EQ_W(ExtractFormulaMarkdown(NormalizeFormulaResult("xfs", xfs)), L"$a+b$");
}

static void TestEmpty() {
    json r = {{"words_result", json::array()}};
    CHECK_EQ_W(ExtractText(r), L"");
    CHECK(ToTextItems(r, 10, 10).empty());
}

int main() {
    TestLatinLines();
    TestCjkAndPunctuation();
    TestVerticalLayout();
    TestUnpositionedText();
    TestBoxesClampedToImage();
    TestNormalizeEngines();
    TestNormalizeErrors();
    TestFormula();
    TestEmpty();
    return testing::Finish("baimiao_result_tests");
}
