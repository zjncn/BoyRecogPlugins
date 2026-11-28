cmake_minimum_required(VERSION 3.20)
project(BoyRecogPlugins LANGUAGES CXX RC)

if(NOT MSVC)
  message(FATAL_ERROR "只支持 MSVC 工具链（Visual Studio 2019/2022）。")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "保益悦听是 32 位程序，插件必须编译为 x86：cmake -A Win32")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 静态链接 CRT，插件目录里不需要额外的运行库。
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out")

set(BOYRECOG_VERSION "0.0.0.0" CACHE STRING "插件版本，格式 a.b.c.d（各段 0-65535）")
if(NOT BOYRECOG_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
  message(FATAL_ERROR "BOYRECOG_VERSION 必须是四段数字，例如 2026.11.28.1，当前：${BOYRECOG_VERSION}")
endif()
set(BOYRECOG_VERSION_COMMA "${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},${CMAKE_MATCH_4}")

add_compile_definitions(
  UNICODE _UNICODE
  WIN32_LEAN_AND_MEAN NOMINMAX
  WINVER=0x0601 _WIN32_WINNT=0x0601
  _CRT_SECURE_NO_WARNINGS)
add_compile_options(/utf-8 /W4 /permissive- /EHsc /Zc:__cplusplus /MP /sdl)
add_link_options(/DYNAMICBASE /NXCOMPAT /SAFESEH)

# ------------------------------------------------------------------ 公共库
add_library(boyrecog_common STATIC
  src/common/util.cpp
  src/common/http.cpp
  src/common/image.cpp
  src/common/store.cpp
  src/common/dialog.cpp)
target_include_directories(boyrecog_common PUBLIC
  include src/common third_party)
target_link_libraries(boyrecog_common PUBLIC
  winhttp windowscodecs ole32 oleaut32 shell32 user32 crypt32 bcrypt rpcrt4)

# 生成带版本资源的 DLL；ProductName / ProductVersion 不能为空（读屏据此识别插件）。
function(add_boy_plugin TARGET PRODUCT_NAME FILE_DESCRIPTION)
  set(BOY_DLL_NAME "${TARGET}")
  set(BOY_PRODUCT_NAME "${PRODUCT_NAME}")
  set(BOY_FILE_DESCRIPTION "${FILE_DESCRIPTION}")
  configure_file(src/common/plugin.rc.in "${CMAKE_BINARY_DIR}/rc/${TARGET}.rc" @ONLY)
  add_library(${TARGET} SHARED
    ${ARGN}
    "${CMAKE_BINARY_DIR}/rc/${TARGET}.rc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/${PLUGIN_DIR}/${TARGET}.def")
  target_link_libraries(${TARGET} PRIVATE boyrecog_common)
  set_target_properties(${TARGET} PROPERTIES PREFIX "" OUTPUT_NAME "${TARGET}")
endfunction()

# ------------------------------------------------------------------ 白描结果解析（插件与测试共用）
add_library(baimiao_result STATIC src/baimiao/baimiao_result.cpp)
target_include_directories(baimiao_result PUBLIC src/baimiao)
target_link_libraries(baimiao_result PUBLIC boyrecog_common)

# ------------------------------------------------------------------ 插件
set(PLUGIN_DIR bemyeyes)
add_boy_plugin(BoyRecogBeMyEyes
  "Be My AI 识别插件"
  "保益悦听 Be My AI 图片描述插件"
  src/bemyeyes/plugin.cpp
  src/bemyeyes/bemyeyes.cpp)

set(PLUGIN_DIR baimiao)
add_boy_plugin(BoyRecogBaimiao
  "白描识别插件"
  "保益悦听白描文字识别与公式识别插件"
  src/baimiao/plugin.cpp
  src/baimiao/baimiao.cpp)
target_link_libraries(BoyRecogBaimiao PRIVATE baimiao_result)

# ------------------------------------------------------------------ 测试
enable_testing()

# 实机探针：需要联网，不加入 ctest。cmake -DBOYRECOG_LIVE_PROBE=ON 后构建 live_probe。
option(BOYRECOG_LIVE_PROBE "构建需联网的实机探针 live_probe" OFF)
if(BOYRECOG_LIVE_PROBE)
  add_executable(live_probe tests/live_probe.cpp src/bemyeyes/bemyeyes.cpp src/baimiao/baimiao.cpp)
  target_include_directories(live_probe PRIVATE src/bemyeyes src/baimiao)
  target_link_libraries(live_probe PRIVATE baimiao_result)

  # 打开插件的设置对话框并枚举控件（需要交互式桌面）。
  add_executable(dialog_probe tests/dialog_probe.cpp)
  target_link_libraries(dialog_probe PRIVATE boyrecog_common)
endif()
add_executable(baimiao_result_tests tests/baimiao_result_tests.cpp)
target_link_libraries(baimiao_result_tests PRIVATE baimiao_result)
add_test(NAME baimiao_result COMMAND baimiao_result_tests)

add_executable(common_tests tests/common_tests.cpp)
target_link_libraries(common_tests PRIVATE boyrecog_common)
add_test(NAME common COMMAND common_tests)

# 参数：DLL 路径、期望的 ProductName、是否应导出图片描述(1/0)、是否应导出 OCR(1/0)
add_executable(plugin_smoke_tests tests/plugin_smoke_tests.cpp)
target_link_libraries(plugin_smoke_tests PRIVATE boyrecog_common version)
add_test(NAME smoke_bemyeyes
  COMMAND plugin_smoke_tests "$<TARGET_FILE:BoyRecogBeMyEyes>" "Be My AI 识别插件" 1 0)
add_test(NAME smoke_baimiao
  COMMAND plugin_smoke_tests "$<TARGET_FILE:BoyRecogBaimiao>" "白描识别插件" 0 1)
