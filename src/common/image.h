// 基于 WIC 的图片处理：读取尺寸、转换为 PNG、缩放并重新编码。
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "util.h"

namespace boy {

struct EncodedImage {
    std::vector<uint8_t> bytes;
    uint32_t width = 0;
    uint32_t height = 0;
};

bool IsPng(const void* data, size_t size);

// 读取图片宽高；无法识别时抛出 PluginError(kImage)。
void GetImageSize(const void* data, size_t size, uint32_t* width, uint32_t* height);

// 返回 PNG 编码数据：输入已是 PNG 时原样复制，否则解码后重新编码。
EncodedImage ToPng(const void* data, size_t size);

// 等比缩小到长宽都不超过 maxDimension（不放大），转 RGB 后编码为 PNG 或 JPEG。
EncodedImage ResizeAndEncode(const void* data, size_t size, uint32_t maxDimension, bool jpeg);

}  // namespace boy
