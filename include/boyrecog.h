// 保益悦听识别插件接口定义（与《保益识别插件开发说明》第 3~5 节一致）。
// 所有导出函数均为 extern "C" + __cdecl，名称通过 .def 文件导出。
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef uint64_t BoyRecogCapabilities;
typedef int32_t BoyRecogItemType;
typedef int32_t BoyRecogDescriptionDetail;
typedef int32_t BoyRecogMessageRole;

enum : BoyRecogCapabilities
{
    BOY_RECOG_CAP_OCR             = 1ULL,
    BOY_RECOG_CAP_AUTO_OCR        = 2ULL,
    BOY_RECOG_CAP_PDF_OCR         = 4ULL,
    BOY_RECOG_CAP_OCR_POSITION    = 32ULL,
    BOY_RECOG_CAP_OCR_OTHER_TYPES = 64ULL,
    BOY_RECOG_CAP_IMAGE_BRIEF     = 512ULL,
    BOY_RECOG_CAP_IMAGE_DETAILED  = 1024ULL,
    BOY_RECOG_CAP_ICON            = 8192ULL
};

enum : BoyRecogItemType
{
    BOY_RECOG_ITEM_ICON            = 0,
    BOY_RECOG_ITEM_ICON_WITH_LABEL = 1,
    BOY_RECOG_ITEM_TEXT            = 3,
    BOY_RECOG_ITEM_IMAGE           = 4
};

enum : BoyRecogDescriptionDetail
{
    BOY_RECOG_DESCRIPTION_BRIEF    = 0,
    BOY_RECOG_DESCRIPTION_DETAILED = 1
};

enum : BoyRecogMessageRole
{
    BoyRecogMessageUser      = 0,
    BoyRecogMessageAssistant = 1
};

#pragma pack(push, 8)

struct BoyRecogEngineInfo
{
    const wchar_t* name;
    BoyRecogCapabilities capabilities;
};

struct BoyRecogRect
{
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

struct BoyRecogCharInfo
{
    const wchar_t* text;
    BoyRecogRect box;
};

struct BoyRecogMessage
{
    BoyRecogMessageRole role;
    const wchar_t* text;
};

#pragma pack(pop)

typedef void(__cdecl* BoyRecogEngineListCallback)(
    const BoyRecogEngineInfo* engines,
    size_t engineCount,
    void* userData);

typedef void(__cdecl* BoyRecogTextCallback)(
    const wchar_t* text,
    void* userData);

typedef void(__cdecl* BoyRecogItemCallback)(
    BoyRecogItemType itemType,
    const wchar_t* text,
    const BoyRecogRect* box,
    const BoyRecogCharInfo* chars,
    size_t charCount,
    void* userData);

typedef void(__cdecl* BoyRecogImageDescriptionCallback)(
    const wchar_t* text,
    const wchar_t* prompt,
    bool done,
    void* userData);

typedef void(__cdecl* BoyRecogImageChatCallback)(
    const wchar_t* text,
    const wchar_t* prompt,
    bool done,
    void* userData);

// 以下导出函数按插件能力选择性实现；声明仅供参考与测试使用。
extern "C" {

int __cdecl BoyRecogInit();
int __cdecl BoyRecogUninit();

int __cdecl BoyRecogSettings(const wchar_t* engineName);

int __cdecl BoyRecogGetEngineList(
    BoyRecogEngineListCallback callback, void* userData);

int __cdecl BoyRecogOcrText(
    const wchar_t* engineName,
    const char* imageData, size_t imageSize,
    BoyRecogTextCallback callback, void* userData);

int __cdecl BoyRecogOcrItems(
    const wchar_t* engineName,
    const char* imageData, size_t imageSize,
    int includeOtherTypes,
    BoyRecogItemCallback callback, void* userData);

int __cdecl BoyRecogDescribeImage(
    const wchar_t* engineName,
    const char* imageData, size_t imageSize,
    BoyRecogDescriptionDetail detail,
    BoyRecogImageDescriptionCallback callback, void* userData);

int __cdecl BoyRecogImageChat(
    const wchar_t* engineName,
    const char* imageData, size_t imageSize,
    const wchar_t* prompt,
    const BoyRecogMessage* messages, size_t messageCount,
    BoyRecogImageChatCallback callback, void* userData);

int __cdecl BoyRecogRecognizeIcon(
    const wchar_t* engineName,
    const char* imageData, size_t imageSize,
    BoyRecogTextCallback callback, void* userData);

}
