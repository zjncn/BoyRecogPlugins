[CmdletBinding()]
param(
    # CMake 输出目录，例如 _build/out/Release（里面有 BoyRecog*.dll）
    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string] $BuildDirectory,

    # 发布文件输出目录
    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string] $OutputDirectory,

    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[0-9]+(\.[0-9]+){3}$')]
    [string] $Version
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# 每个插件一个文件夹，压缩包根目录就是该文件夹，可直接解压到
# %APPDATA%\BoyPcReader\plugins\Recognition\ 下使用。
# 文件夹名与 DLL 文件名、插件名称是三件不同的事（开发说明 1.3 节），这里特意用更易读的文件夹名。
# info.json 是悦听商店实用工具识别插件包用的元数据；minBoyVersion 参考现有 BoyRecogPaddle 插件声明的
# 同一接口版本下限（v12.13），并非官方另行确认的数字，版本变化后请核实调整。
# StoreVersion 是商店里展示的语义化版本号（工具校验必须是 vX.Y.Z 三段式），与 DLL 内部四段式的
# ProductVersion（$Version 参数，如 2026.11.28.1）是两套独立编号，发新版时手动按需递增。
$plugins = @(
    @{
        Dll = 'BoyRecogBeMyEyes'; Folder = 'Be My Eyes'; Title = 'Be My AI 识别插件'
        Description = '基于 Be My AI（Be My Eyes）的图片描述与追问插件，协议移植自 visAware。'
        MinBoyVersion = 'v12.13'
        StoreVersion = 'v1.0.0'
    },
    @{
        Dll = 'BoyRecogBaimiao'; Folder = '白描'; Title = '白描识别插件'
        Description = '基于白描网页版的文字识别与公式识别插件，协议移植自 visAware。'
        MinBoyVersion = 'v12.13'
        StoreVersion = 'v1.0.0'
    }
)
$author = '毛毛虫'

$repositoryRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$buildPath = (Resolve-Path -LiteralPath $BuildDirectory).Path
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$output = (Resolve-Path -LiteralPath $OutputDirectory).Path
$staging = Join-Path ([IO.Path]::GetTempPath()) ('BoyRecogPackage-' + [Guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($staging) | Out-Null

Add-Type -AssemblyName System.IO.Compression.FileSystem

try {
    $assetNames = @()
    foreach ($plugin in $plugins) {
        $dll = Join-Path $buildPath ($plugin.Dll + '.dll')
        if (-not (Test-Path -LiteralPath $dll -PathType Leaf)) {
            throw "找不到插件 DLL：$dll"
        }

        # staging/<DLL名>/<插件文件夹>/...  →  zip 根目录是“插件文件夹”
        $zipRoot = Join-Path $staging $plugin.Dll
        $pluginFolder = Join-Path $zipRoot $plugin.Folder
        [IO.Directory]::CreateDirectory($pluginFolder) | Out-Null
        Copy-Item -LiteralPath $dll -Destination $pluginFolder
        Copy-Item -LiteralPath (Join-Path $repositoryRoot 'COPYING.txt') -Destination $pluginFolder

        $info = [ordered]@{
            type = 'recognition_plugin'
            name = $plugin.Dll
            variant = ''
            displayName = $plugin.Title
            description = $plugin.Description
            author = $author
            version = $plugin.StoreVersion
            minBoyVersion = $plugin.MinBoyVersion
            mainFile = ($plugin.Dll + '.dll')
        }
        [IO.File]::WriteAllText(
            (Join-Path $pluginFolder 'info.json'),
            ($info | ConvertTo-Json),
            [Text.UTF8Encoding]::new($false))

        $readme = @"
$($plugin.Title) $Version

保益悦听识别插件（32 位）。解压后把整个 $($plugin.Folder) 文件夹放到
  %APPDATA%\BoyPcReader\plugins\Recognition\
下，重启保益悦听后在识别引擎管理器中启用，并通过“引擎设置”登录。

登录信息保存在 <文档>\BoyPcReader\plugins\Recognition\$($plugin.Folder)\ 下（Windows DPAPI 加密）。

许可证：GNU GPL v2（见 COPYING.txt）。本插件的协议实现移植自 visAware
(https://github.com/cary-rowen/visAware)。
"@
        [IO.File]::WriteAllText((Join-Path $pluginFolder 'README.txt'), $readme, [Text.UTF8Encoding]::new($true))

        $zip = Join-Path $output ($plugin.Dll + '.zip')
        if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
        [IO.Compression.ZipFile]::CreateFromDirectory(
            $zipRoot, $zip, [IO.Compression.CompressionLevel]::Optimal, $false)

        Copy-Item -LiteralPath $dll -Destination $output -Force
        $assetNames += ($plugin.Dll + '.zip')
        $assetNames += ($plugin.Dll + '.dll')
    }

    $lines = foreach ($name in $assetNames) {
        $hash = (Get-FileHash -LiteralPath (Join-Path $output $name) -Algorithm SHA256).Hash.ToLowerInvariant()
        "$hash *$name"
    }
    [IO.File]::WriteAllText(
        (Join-Path $output 'SHA256SUMS.txt'),
        (($lines -join "`n") + "`n"),
        [Text.UTF8Encoding]::new($false))

    Get-ChildItem -LiteralPath $output | Format-Table Name, Length
}
finally {
    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
    $resolved = [IO.Path]::GetFullPath($staging)
    if ($resolved.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase) -and
        [IO.Path]::GetFileName($resolved) -match '^BoyRecogPackage-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $resolved -Recurse -Force -ErrorAction SilentlyContinue
    }
}
