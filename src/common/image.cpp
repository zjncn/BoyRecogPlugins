#include "image.h"

#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace boy {

namespace {

// 为当前线程初始化 COM；线程已用其他套间模式初始化时（RPC_E_CHANGED_MODE）直接复用。
struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
};

[[noreturn]] void ThrowImageError() {
    throw PluginError(kImage, L"无法处理图片：格式不受支持或数据已损坏。");
}

void Check(HRESULT hr) {
    if (FAILED(hr)) ThrowImageError();
}

ComPtr<IWICImagingFactory> CreateFactory() {
    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    return factory;
}

// 解码第一帧。stream 必须在返回值使用期间保持有效，因此一并返回。
struct Decoded {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapFrameDecode> frame;
};

Decoded Decode(IWICImagingFactory* factory, const void* data, size_t size) {
    if (!data || size == 0 || size > 0x7fffffffu) ThrowImageError();
    Decoded d;
    Check(factory->CreateStream(&d.stream));
    Check(d.stream->InitializeFromMemory(const_cast<BYTE*>(static_cast<const BYTE*>(data)),
                                         static_cast<DWORD>(size)));
    ComPtr<IWICBitmapDecoder> decoder;
    Check(factory->CreateDecoderFromStream(d.stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder));
    Check(decoder->GetFrame(0, &d.frame));
    return d;
}

std::vector<uint8_t> EncodeToMemory(IWICImagingFactory* factory, IWICBitmapSource* source, uint32_t width,
                                    uint32_t height, bool jpeg, const WICPixelFormatGUID& format) {
    ComPtr<IStream> memory;
    Check(CreateStreamOnHGlobal(nullptr, TRUE, &memory));

    ComPtr<IWICBitmapEncoder> encoder;
    Check(factory->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &encoder));
    Check(encoder->Initialize(memory.Get(), WICBitmapEncoderNoCache));

    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    Check(encoder->CreateNewFrame(&frame, &props));
    if (jpeg && props) {
        PROPBAG2 option = {};
        option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_R4;
        value.fltVal = 0.85f;
        props->Write(1, &option, &value);  // 写入失败时使用编码器默认质量
    }
    Check(frame->Initialize(props.Get()));
    Check(frame->SetSize(width, height));
    WICPixelFormatGUID requested = format;
    Check(frame->SetPixelFormat(&requested));
    Check(frame->WriteSource(source, nullptr));
    Check(frame->Commit());
    Check(encoder->Commit());

    STATSTG stat = {};
    Check(memory->Stat(&stat, STATFLAG_NONAME));
    size_t length = static_cast<size_t>(stat.cbSize.QuadPart);
    LARGE_INTEGER zero = {};
    Check(memory->Seek(zero, STREAM_SEEK_SET, nullptr));
    std::vector<uint8_t> out(length);
    ULONG read = 0;
    Check(memory->Read(out.data(), static_cast<ULONG>(length), &read));
    out.resize(read);
    return out;
}

}  // namespace

bool IsPng(const void* data, size_t size) {
    static const unsigned char kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    return data && size >= 8 && std::memcmp(data, kSignature, 8) == 0;
}

void GetImageSize(const void* data, size_t size, uint32_t* width, uint32_t* height) {
    if (IsPng(data, size) && size >= 24) {
        // PNG：IHDR 紧跟 8 字节签名后的 8 字节块头，宽高为大端 32 位。
        const unsigned char* p = static_cast<const unsigned char*>(data);
        uint32_t w = (uint32_t(p[16]) << 24) | (uint32_t(p[17]) << 16) | (uint32_t(p[18]) << 8) | p[19];
        uint32_t h = (uint32_t(p[20]) << 24) | (uint32_t(p[21]) << 16) | (uint32_t(p[22]) << 8) | p[23];
        if (w > 0 && h > 0) {
            *width = w;
            *height = h;
            return;
        }
    }
    ComScope com;
    ComPtr<IWICImagingFactory> factory = CreateFactory();
    Decoded d = Decode(factory.Get(), data, size);
    UINT w = 0, h = 0;
    Check(d.frame->GetSize(&w, &h));
    if (w == 0 || h == 0) ThrowImageError();
    *width = w;
    *height = h;
}

EncodedImage ToPng(const void* data, size_t size) {
    if (!data || size == 0) ThrowImageError();
    EncodedImage out;
    if (IsPng(data, size)) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        out.bytes.assign(p, p + size);
        GetImageSize(data, size, &out.width, &out.height);
        return out;
    }
    ComScope com;
    ComPtr<IWICImagingFactory> factory = CreateFactory();
    Decoded d = Decode(factory.Get(), data, size);
    UINT w = 0, h = 0;
    Check(d.frame->GetSize(&w, &h));
    if (w == 0 || h == 0) ThrowImageError();
    ComPtr<IWICFormatConverter> converter;
    Check(factory->CreateFormatConverter(&converter));
    Check(converter->Initialize(d.frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom));
    out.bytes = EncodeToMemory(factory.Get(), converter.Get(), w, h, false, GUID_WICPixelFormat32bppBGRA);
    out.width = w;
    out.height = h;
    return out;
}

EncodedImage ResizeAndEncode(const void* data, size_t size, uint32_t maxDimension, bool jpeg) {
    if (maxDimension == 0) ThrowImageError();
    ComScope com;
    ComPtr<IWICImagingFactory> factory = CreateFactory();
    Decoded d = Decode(factory.Get(), data, size);
    UINT w = 0, h = 0;
    Check(d.frame->GetSize(&w, &h));
    if (w == 0 || h == 0) ThrowImageError();

    // 转为不含透明通道的 24 位 RGB（与 PIL 的 convert("RGB") 一致）。
    ComPtr<IWICFormatConverter> converter;
    Check(factory->CreateFormatConverter(&converter));
    Check(converter->Initialize(d.frame.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom));

    ComPtr<IWICBitmapSource> source = converter;
    UINT newW = w, newH = h;
    if (w > maxDimension || h > maxDimension) {
        double scale = std::min(static_cast<double>(maxDimension) / w, static_cast<double>(maxDimension) / h);
        newW = std::max<UINT>(1, static_cast<UINT>(std::lround(w * scale)));
        newH = std::max<UINT>(1, static_cast<UINT>(std::lround(h * scale)));
        ComPtr<IWICBitmapScaler> scaler;
        Check(factory->CreateBitmapScaler(&scaler));
        Check(scaler->Initialize(converter.Get(), newW, newH, WICBitmapInterpolationModeFant));
        source = scaler;
    }

    EncodedImage out;
    out.bytes = EncodeToMemory(factory.Get(), source.Get(), newW, newH, jpeg, GUID_WICPixelFormat24bppBGR);
    out.width = newW;
    out.height = newH;
    return out;
}

}  // namespace boy
