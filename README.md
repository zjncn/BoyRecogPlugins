# 保益悦听识别插件

为**保益悦听**读屏软件编写的两个识别插件（C++，32 位 DLL），接口遵循《保益识别插件开发说明》。
协议实现移植自 NVDA 插件 [visAware](https://github.com/cary-rowen/visAware)。

| 插件 | DLL | 引擎 | 能力 |
| --- | --- | --- | --- |
| Be My AI 识别插件 | `BoyRecogBeMyEyes.dll` | Be My AI | 详细图片描述、围绕同一张图片的追问 |
| 白描识别插件 | `BoyRecogBaimiao.dll` | 白描文字识别 | 文字识别、PDF 识别、带位置的结构化识别 |
| | | 白描公式识别 | 文字识别、PDF 识别（输出文字与 LaTeX 公式） |

## 下载与安装

同时发布在 GitHub 和 GitCode（国内下载更快），两边都提供免版本号、始终指向最新发布的固定直链：

| | Be My AI 识别插件 | 白描识别插件 |
| --- | --- | --- |
| GitHub（官方支持的固定写法） | <https://github.com/zjncn/BoyRecogPlugins/releases/latest/download/BoyRecogBeMyEyes.zip> | <https://github.com/zjncn/BoyRecogPlugins/releases/latest/download/BoyRecogBaimiao.zip> |
| GitCode | <https://api.gitcode.com/api/v5/repos/zjn046/BoyRecogPlugins/releases/latest/attach_files/BoyRecogBeMyEyes.zip/download> | <https://api.gitcode.com/api/v5/repos/zjn046/BoyRecogPlugins/releases/latest/attach_files/BoyRecogBaimiao.zip/download> |

也可以在 [GitHub 发行版](https://github.com/zjncn/BoyRecogPlugins/releases) 或
[GitCode 发行版](https://gitcode.com/zjn046/BoyRecogPlugins/-/releases) 页面按版本浏览和下载。
把解压出的文件夹（`Be My Eyes` / `白描`）放到：

```
%APPDATA%\BoyPcReader\plugins\Recognition\
```

重启保益悦听，在识别引擎管理器里启用引擎，选中后点“引擎设置”登录账号。
发行版同时提供单独的 DLL 和 `SHA256SUMS.txt`，也可以用悦听商店实用工具自行打包上架。

登录信息（令牌、设备标识）用 Windows DPAPI 加密，保存在
`<文档>\BoyPcReader\plugins\Recognition\<插件文件夹名>\` 下，升级插件不会丢失。**不保存密码。**

## 重要说明

- **白描**使用的是白描网页版的**非公开接口**，可能随时变化或失效；设备数量、额度、功能由白描决定。
  在本插件里退出登录只清除本机登录，不保证白描账号下的设备被注销，不再使用的设备请在白描手机 App 里退出。
- **Be My AI** 的接口同样来自 visAware 的逆向实现，不支持自定义提示词和流式输出；
  图片和问题会发送给 Be My Eyes，请遵守其服务条款。
- 白描引擎**没有声明“自动 OCR”能力**（读屏监视场景会反复调用，容易耗尽额度甚至触发账号限制）。
  需要的话修改 `src/baimiao/plugin.cpp` 里的 `kOcrCapabilities`。
- 追问：Be My AI 的聊天在服务端是有状态的，插件在内存里按“图片 + 首次回答”记住聊天；
  如果记不到（例如插件被重新加载），会新开一个聊天并把历史对话一并发给 Be My AI。

## 构建

需要 Visual Studio 2019/2022（C++ 桌面开发）和 CMake 3.20+。**必须编译为 x86**：

```powershell
cmake -S . -B _build -A Win32 "-DBOYRECOG_VERSION=2026.11.28.1"
cmake --build _build --config Release
ctest --test-dir _build -C Release --output-on-failure
```

产物在 `_build/out/Release/`。静态链接 CRT，只依赖系统 DLL（WinHTTP、WIC、DPAPI）。
注意 PowerShell 里要给 `-D...=2026.11.28.1` 加引号，否则会被拆开。

测试包括：白描结果解析的单元测试、通用函数/WIC 图片处理测试，以及**冒烟测试**——
像读屏一样加载 DLL，核对导出表、版本资源（ProductName/ProductVersion）、引擎能力位是否合法、非法参数是否被拒绝。

### 实机验证（需要账号，会联网）

```powershell
cmake -S . -B _build -A Win32 "-DBOYRECOG_LIVE_PROBE=ON"
cmake --build _build --config Release --target live_probe
$env:BOY_BMY_EMAIL = "..."; $env:BOY_BMY_PASSWORD = "..."          # Be My Eyes
$env:BOY_BAIMIAO_ACCOUNT = "..."; $env:BOY_BAIMIAO_PASSWORD = "..." # 白描
_build\out\Release\live_probe.exe C:\path\to\test.png
```

不设环境变量时只会用明显虚假的账号探测登录接口，确认网络链路和错误处理正常。
令牌保存在 `BOYRECOG_CONFIG_DIR`（默认 `.\live_probe_config`），不会写进真实的文档目录。

## 发布

GitHub 和 GitCode 两边各有一套独立的发布工作流，互不依赖，哪边想发就手动跑哪个。

### 发布到 GitHub Release

源码和发布都在 GitHub，不需要额外的令牌——`gh release create` 用 Actions 自带的
`GITHUB_TOKEN` 就能创建 Release，仓库 Settings 里把 Actions 权限设为 Read and write 即可。

在 Actions 里手动运行 **Publish GitHub Release**，填写更新日志。工作流会：
- 按中国时间计算版本号 `年.月.日.序号`（序号取已有 Release 里当天最大值 + 1），写进 DLL 的版本资源；
- 编译 x86、跑全部测试、打包；
- 一步创建 Release 并上传全部文件。

### 发布到 GitCode

1. 在 GitCode 建一个公开仓库（默认 `zjn046/BoyRecogPlugins`，**要有 `main` 分支和至少一次提交**，建仓时勾选初始化 README 即可）。
   换了账号或仓库名，在 GitHub 仓库的 Settings → Secrets and variables → Actions → Variables 里设置
   `GITCODE_OWNER`、`GITCODE_REPOSITORY`，不用改工作流。
2. 在 GitHub 仓库的 Secrets 里添加 `GITCODE_TOKEN`（GitCode 个人访问令牌，需要仓库读写权限）：
   `gh secret set GITCODE_TOKEN`。
3. 在 Actions 里手动运行 **Publish Windows Release**，填写更新日志。工作流会：
   - 按中国时间计算版本号 `年.月.日.序号`（序号取 GitCode 现有 Release 里当天最大值 + 1），写进 DLL 的版本资源；
   - 编译 x86、跑全部测试、打包；
   - 先建预发布 Release → 上传全部文件并校验 → 再提升为正式版（失败可重跑，会续传）。

| 工作流 | 作用 |
| --- | --- |
| `build.yml` | 每次推送/PR：编译、测试、打包，上传到 Actions 产物 |
| `publish-github-release.yml` | 手动：编译、测试、发布到 GitHub Release |
| `publish-windows-release.yml` | 手动：编译、测试、发布到 GitCode Release |
| `update-gitcode-release-notes.yml` | 手动：修改已发布的 GitCode Release 更新日志 |

## 目录结构

```
include/boyrecog.h        接口定义（与开发说明一致）
src/common/               WinHTTP 客户端、WIC 图片处理、DPAPI 存储、登录对话框
src/bemyeyes/             Be My AI：登录、Engine.IO 网关、图片上传、追问
src/baimiao/              白描：登录、上传、轮询；结果归一化与按行/列排版
tests/                    单元测试、冒烟测试、实机探针
build/                    打包与 GitCode 发布脚本
```

## 许可证

GNU GPL v2（见 `COPYING.txt`）。协议实现移植自 [visAware](https://github.com/cary-rowen/visAware)（GPL v2）；
第三方组件见 `THIRD_PARTY_NOTICES.md`。按 GPL 要求，分发二进制时需要同时提供对应源代码。
