#include <windows.h>

#include <cstring>
#include <vector>

#include "http.h"
#include "image.h"
#include "test_framework.h"

using namespace boy;

// 生成一张 w×h 的 24 位 BMP（纯色），用来测试 WIC 解码/编码链路。
static std::vector<uint8_t> MakeBmp(int w, int h) {
    int rowSize = (w * 3 + 3) / 4 * 4;
    uint32_t pixelBytes = static_cast<uint32_t>(rowSize * h);
    std::vector<uint8_t> bmp(54 + pixelBytes, 0);
    auto put32 = [&](size_t off, uint32_t v) { std::memcpy(&bmp[off], &v, 4); };
    auto put16 = [&](size_t off, uint16_t v) { std::memcpy(&bmp[off], &v, 2); };
    bmp[0] = 'B';
    bmp[1] = 'M';
    put32(2, static_cast<uint32_t>(bmp.size()));
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<uint32_t>(w));
    put32(22, static_cast<uint32_t>(h));
    put16(26, 1);
    put16(28, 24);
    put32(34, pixelBytes);
    for (size_t i = 54; i < bmp.size(); ++i) bmp[i] = static_cast<uint8_t>(0x80 + (i % 64));
    return bmp;
}

static void TestHashAndEncoding() {
    CHECK_EQ_S(Sha1Hex("abc", 3), "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK_EQ_S(Sha256Hex("abc", 3), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK_EQ_S(Base64Encode("", 0), "");
    CHECK_EQ_S(Base64Encode("f", 1), "Zg==");
    CHECK_EQ_S(Base64Encode("fo", 2), "Zm8=");
    CHECK_EQ_S(Base64Encode("foo", 3), "Zm9v");
    CHECK_EQ_S(Base64Encode("foob", 4), "Zm9vYg==");
    CHECK_EQ_S(UrlEncode("a b&c=中"), "a%20b%26c%3D%E4%B8%AD");
    CHECK_EQ_S(BuildQuery({{"mime_type", "image/png"}, {"x", "1 2"}}), "mime_type=image%2Fpng&x=1%202");
}

static void TestUuid() {
    std::string u = NewUuid();
    CHECK(IsUuid(u));
    CHECK(u != NewUuid());
    CHECK(!IsUuid("not-a-uuid"));
    CHECK(IsUuid("123e4567-e89b-12d3-a456-426614174000"));
}

static void TestStrings() {
    CHECK_EQ_W(TrimW(L"  \t你好 \r\n"), L"你好");
    CHECK_EQ_W(TrimW(L"　全角空格　"), L"全角空格");
    CHECK_EQ_W(Utf8ToWide(WideToUtf8(L"中文 abc 😀")), L"中文 abc 😀");
    CHECK_EQ_S(ToLowerAscii("AbC-中"), "abc-中");
}

static void TestMultipart() {
    MultipartBody body;
    body.AddField("key", "value");
    body.AddFile("file", "a.png", "image/png", "\x01\x02", 2);
    std::string content = body.Finish();
    CHECK(content.find("Content-Disposition: form-data; name=\"key\"\r\n\r\nvalue\r\n") != std::string::npos);
    CHECK(content.find("filename=\"a.png\"") != std::string::npos);
    CHECK(content.size() > 2 && content.substr(content.size() - 4) == "--\r\n");
    CHECK(body.ContentType().find("multipart/form-data; boundary=") == 0);
}

static void TestImages() {
    std::vector<uint8_t> bmp = MakeBmp(30, 20);
    CHECK(!IsPng(bmp.data(), bmp.size()));

    uint32_t w = 0, h = 0;
    GetImageSize(bmp.data(), bmp.size(), &w, &h);
    CHECK(w == 30 && h == 20);

    EncodedImage png = ToPng(bmp.data(), bmp.size());
    CHECK(IsPng(png.bytes.data(), png.bytes.size()));
    CHECK(png.width == 30 && png.height == 20);

    // 已经是 PNG 时原样返回。
    EncodedImage again = ToPng(png.bytes.data(), png.bytes.size());
    CHECK(again.bytes == png.bytes);
    GetImageSize(png.bytes.data(), png.bytes.size(), &w, &h);
    CHECK(w == 30 && h == 20);

    // 等比缩小，长边不超过 10。
    EncodedImage small = ResizeAndEncode(png.bytes.data(), png.bytes.size(), 10, false);
    CHECK(small.width == 10 && small.height == 7);
    CHECK(IsPng(small.bytes.data(), small.bytes.size()));

    // 不放大。
    EncodedImage same = ResizeAndEncode(png.bytes.data(), png.bytes.size(), 2000, true);
    CHECK(same.width == 30 && same.height == 20);
    CHECK(same.bytes.size() > 2 && same.bytes[0] == 0xFF && same.bytes[1] == 0xD8);  // JPEG

    CHECK_THROWS(ToPng("garbage", 7));
    CHECK_THROWS(ToPng(nullptr, 0));
    CHECK_THROWS(GetImageSize("garbage", 7, &w, &h));
}

int main() {
    TestHashAndEncoding();
    TestUuid();
    TestStrings();
    TestMultipart();
    TestImages();
    return testing::Finish("common_tests");
}
