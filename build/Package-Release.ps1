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
$plugins = @(
    @{ Dll = 'BoyRecogBeMyEyes'; Folder = 'BeMyEyes'; Title = 'Be My AI 识别插件' },
    @{ Dll = 'BoyRecogBaimiao'; Folder = 'Baimiao'; Title = '白描识别插件' }
)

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
