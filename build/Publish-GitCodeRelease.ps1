[CmdletBinding()]
param(
    [string] $AccessToken = $env:GITCODE_TOKEN,

    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string] $Owner,

    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string] $Repository,

    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string] $TagName,

    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string] $ReleaseName,

    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string] $NotesPath,

    [ValidateNotNullOrEmpty()]
    [string] $TargetCommitish = 'main',

    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string[]] $AssetPaths,

    [switch] $PreRelease,

    # 生产环境跨国上传大文件用，测试里传小值让失败场景快速跑完，不用真的等退避延迟。
    [ValidateRange(1, 100)]
    [int] $UploadMaxAttempts = 50,

    [ValidateRange(0, 3600)]
    [int] $UploadRetryBaseDelaySeconds = 5
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$apiRoot = 'https://api.gitcode.com/api/v5'
$manifestName = 'release-manifest.json'
$maximumAssetBytes = 512MB

function Assert-RepositoryComponent([string] $Value, [string] $Name) {
    if ([string]::IsNullOrWhiteSpace($Value) -or
        $Value.Length -gt 100 -or
        $Value -notmatch '^[A-Za-z0-9_.-]+$') {
        throw "$Name is not a valid GitCode repository component."
    }
}

function Get-HttpStatusCode([Management.Automation.ErrorRecord] $ErrorRecord) {
    $response = $ErrorRecord.Exception.Response
    if ($null -eq $response) {
        return $null
    }

    try {
        return [int] $response.StatusCode
    }
    catch {
        return $null
    }
}

function Invoke-GitCodeJson {
    param(
        [Parameter(Mandatory = $true)]
        [ValidateSet('GET', 'POST', 'PATCH')]
        [string] $Method,

        [Parameter(Mandatory = $true)]
        [Uri] $Uri,

        [AllowNull()]
        [object] $Body
    )

    $parameters = @{
        Method = $Method
        Uri = $Uri
        Headers = $script:gitCodeHeaders
        ErrorAction = 'Stop'
    }
    if ($null -ne $Body) {
        $parameters.ContentType = 'application/json; charset=utf-8'
        $parameters.Body = ConvertTo-Json $Body -Depth 8 -Compress
    }

    Invoke-RestMethod @parameters
}

function Get-ReleaseByTag([string] $Tag) {
    $encodedTag = [Uri]::EscapeDataString($Tag)
    $uri = [Uri] "$script:releasesUri/tags/$encodedTag"
    try {
        return Invoke-GitCodeJson -Method GET -Uri $uri -Body $null
    }
    catch {
        if ((Get-HttpStatusCode $_) -eq 404) {
            return $null
        }
        throw
    }
}

function Set-ReleaseStatus([ValidateSet('pre', 'latest')] [string] $Status) {
    $encodedTag = [Uri]::EscapeDataString($TagName)
    $uri = [Uri] "$script:releasesUri/$encodedTag"
    Invoke-GitCodeJson `
        -Method PATCH `
        -Uri $uri `
        -Body @{
            tag_name = $TagName
            name = $ReleaseName
            body = $releaseNotes
            target_commitish = $TargetCommitish
            release_status = $Status
        } | Out-Null
    $updatedRelease = Get-ReleaseByTag $TagName
    if ($null -eq $updatedRelease -or
        [string] $updatedRelease.release_status -ne $Status) {
        throw "GitCode did not change Release '$TagName' to status '$Status'."
    }
    return $updatedRelease
}

function Get-AssetNames([object] $Release) {
    if ($null -eq $Release -or $null -eq $Release.assets) {
        return @()
    }
    @($Release.assets | ForEach-Object { [string] $_.name })
}

function Wait-ForAsset([string] $AssetName) {
    for ($attempt = 1; $attempt -le 30; $attempt++) {
        $release = Get-ReleaseByTag $TagName
        if ($AssetName -in (Get-AssetNames $release)) {
            return
        }
        Start-Sleep -Seconds 2
    }
    throw "GitCode did not register release asset '$AssetName' within 60 seconds."
}

# 只有在还没有同名命令存在时才定义：如果调用方（测试）已经在 global 作用域预先放了一个
# 同名的 mock 函数，就不要在这里再定义一份——PowerShell 里脚本自己定义的函数会优先于
# 外层 global 函数被解析，直接 `function Invoke-CurlUpload { ... }` 会导致脚本永远调用
# 自己这份实现，测试里的 global mock 根本没有机会生效。
if (-not (Get-Command -Name Invoke-CurlUpload -ErrorAction SilentlyContinue)) {
    function Invoke-CurlUpload([Uri] $Uri, [hashtable] $Headers, [string] $Path) {
        $curlHeaderArgs = foreach ($key in $Headers.Keys) {
            '-H'; "${key}: $($Headers[$key])"
        }
        $curlArgs = @(
            '--fail-with-body'
            '--silent'
            '--show-error'
            '--request', 'PUT'
            '--upload-file', $Path
            '--connect-timeout', '30'
            '--speed-limit', '5120'
            '--speed-time', '60'
            '--max-time', '600'
        ) + $curlHeaderArgs + @($Uri.AbsoluteUri)

        & curl.exe @curlArgs
        if ($LASTEXITCODE -ne 0) {
            throw "curl.exe upload failed with exit code $LASTEXITCODE"
        }
    }
}

function Upload-Asset([string] $Path) {
    $assetName = [IO.Path]::GetFileName($Path)
    $encodedTag = [Uri]::EscapeDataString($TagName)
    $encodedName = [Uri]::EscapeDataString($assetName)
    $uploadRequestUri = [Uri] "$script:releasesUri/$encodedTag/upload_url?file_name=$encodedName"

    $maxAttempts = $UploadMaxAttempts
    for ($attempt = 1; $attempt -le $maxAttempts; $attempt++) {
        try {
            # 每次重试都重新领取上传地址：GitCode 的上传直传链接大概率是带有效期的预签名
            # URL，网络中断往往要隔几分钟才重试，直接复用旧链接可能已经过期。
            $upload = Invoke-GitCodeJson -Method GET -Uri $uploadRequestUri -Body $null
            if ([string]::IsNullOrWhiteSpace([string] $upload.url) -or $null -eq $upload.headers) {
                throw "GitCode returned an invalid upload contract for '$assetName'."
            }

            $uploadUri = [Uri] $upload.url
            if ($uploadUri.Scheme -ne [Uri]::UriSchemeHttps -or
                -not [string]::IsNullOrEmpty($uploadUri.UserInfo)) {
                throw "GitCode returned an unsafe upload URL for '$assetName'."
            }

            $uploadHeaders = @{}
            foreach ($property in $upload.headers.PSObject.Properties) {
                $uploadHeaders[$property.Name] = [string] $property.Value
            }
            if ($uploadHeaders.Count -eq 0) {
                throw "GitCode returned no upload headers for '$assetName'."
            }

            # 实测 Invoke-WebRequest 在 GitHub Actions 的 Windows runner 上传大文件到
            # GitCode（跨国长距离链路）时会中途卡住 20 分钟以上才报错，-TimeoutSec 是整体
            # 超时，同样可能被卡满才触发。改用 windows-latest 自带的 curl.exe：
            # --speed-limit/--speed-time 是"持续低于某个速率就判失败"，能在连接真正
            # 卡死时快速失败并进入下一次重试，而不是傻等一个固定的整体超时。包一层具名函数
            # 是为了让测试代码能用同名的 global 函数遮蔽掉
            # 真实的 curl 调用——直接 `& curl.exe` 是外部进程调用，PowerShell 的函数遮蔽
            # 机制拦截不到。
            Invoke-CurlUpload -Uri $uploadUri -Headers $uploadHeaders -Path $Path
            Wait-ForAsset $assetName
            Write-Host "Uploaded GitCode release asset: $assetName"
            return
        }
        catch {
            if ($attempt -ge $maxAttempts) {
                throw
            }
            $delaySeconds = [Math]::Min(60, $UploadRetryBaseDelaySeconds * $attempt)
            Write-Host "Upload of '$assetName' failed on attempt $attempt/${maxAttempts}: $($_.Exception.Message). Retrying in ${delaySeconds}s..."
            Start-Sleep -Seconds $delaySeconds
        }
    }
}

if ([string]::IsNullOrWhiteSpace($AccessToken)) {
    throw 'GITCODE_TOKEN is not configured.'
}
Assert-RepositoryComponent $Owner 'Owner'
Assert-RepositoryComponent $Repository 'Repository'
if ($TagName.Length -gt 128 -or $TagName -notmatch '^v?[0-9]+(?:\.[0-9]+){3}$') {
    throw 'TagName must be a four-part numeric version, optionally prefixed with v.'
}
if ($TargetCommitish.Length -gt 128 -or $TargetCommitish -notmatch '^[A-Za-z0-9_./-]+$') {
    throw 'TargetCommitish is invalid.'
}

$resolvedNotesPath = (Resolve-Path -LiteralPath $NotesPath).Path
$releaseNotes = [IO.File]::ReadAllText($resolvedNotesPath)
if ($releaseNotes.Length -gt 256KB) {
    throw 'Release notes exceed the 256 KiB limit.'
}

$resolvedAssets = @()
$assetNames = [Collections.Generic.HashSet[string]]::new(
    [StringComparer]::Ordinal)
foreach ($assetPath in $AssetPaths) {
    $resolvedPath = (Resolve-Path -LiteralPath $assetPath).Path
    $file = Get-Item -LiteralPath $resolvedPath
    if (-not $file.PSIsContainer -and $file.Length -gt 0 -and
        $file.Length -le $maximumAssetBytes) {
        if (-not $assetNames.Add($file.Name)) {
            throw "Duplicate release asset name: $($file.Name)"
        }
        if ($file.Name -eq $manifestName) {
            throw "$manifestName is generated by this script and must not be supplied."
        }
        $resolvedAssets += $file
        continue
    }
    throw "Release asset is empty, too large, or not a file: $resolvedPath"
}

$ownerPart = [Uri]::EscapeDataString($Owner)
$repositoryPart = [Uri]::EscapeDataString($Repository)
$script:releasesUri = "$apiRoot/repos/$ownerPart/$repositoryPart/releases"
$script:gitCodeHeaders = @{
    Accept = 'application/json'
    'PRIVATE-TOKEN' = $AccessToken
    'User-Agent' = 'BoyRecogPlugins-Publisher/1.0'
}

$manifestDirectory = Join-Path ([IO.Path]::GetTempPath()) (
    'BoyRecogGitCodePublisher-' + [Guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($manifestDirectory) | Out-Null
$manifestPath = Join-Path $manifestDirectory $manifestName
try {
    $manifestAssets = @(
        $resolvedAssets |
            Sort-Object Name |
            ForEach-Object {
                [ordered] @{
                    name = $_.Name
                    size = $_.Length
                    sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
                }
            }
    )
    $manifest = [ordered] @{
        schema_version = 1
        tag_name = $TagName
        assets = $manifestAssets
    }
    [IO.File]::WriteAllText(
        $manifestPath,
        (ConvertTo-Json $manifest -Depth 6),
        [Text.UTF8Encoding]::new($false))

    $manifestFile = Get-Item -LiteralPath $manifestPath
    $assetsToUpload = @($resolvedAssets) + @($manifestFile)
    $requiredNames = @($assetsToUpload.Name)
    $release = Get-ReleaseByTag $TagName
    if ($null -eq $release) {
        # GitCode requires a Release before it can issue attachment upload URLs.
        # Always stage it as a pre-release so the latest-release endpoint never
        # exposes a version whose executable or verification files are missing.
        $release = Invoke-GitCodeJson `
            -Method POST `
            -Uri ([Uri] $script:releasesUri) `
            -Body @{
                tag_name = $TagName
                name = $ReleaseName
                body = $releaseNotes
                target_commitish = $TargetCommitish
                release_status = 'pre'
            }
        Write-Host "Created staged GitCode pre-release: $TagName"
    }
    else {
        Write-Host "GitCode Release already exists; resuming asset verification: $TagName"
    }

    $existingAssetNames = Get-AssetNames $release
    $missingBeforeUpload = @($requiredNames | Where-Object {
        $_ -notin $existingAssetNames
    })
    if ($missingBeforeUpload.Count -gt 0 -and
        [string] $release.release_status -ne 'pre') {
        $release = Set-ReleaseStatus -Status 'pre'
        Write-Host "Moved incomplete GitCode Release back to pre-release: $TagName"
    }

    foreach ($asset in ($assetsToUpload | Sort-Object Name)) {
        if ($asset.Name -notin $existingAssetNames) {
            Upload-Asset $asset.FullName
            $existingAssetNames += $asset.Name
        }
    }

    $verifiedRelease = Get-ReleaseByTag $TagName
    $missingNames = @($requiredNames | Where-Object {
        $_ -notin (Get-AssetNames $verifiedRelease)
    })
    if ($missingNames.Count -gt 0) {
        throw "GitCode Release is missing assets: $($missingNames -join ', ')"
    }

    $finalReleaseStatus = if ($PreRelease) { 'pre' } else { 'latest' }
    if ([string] $verifiedRelease.release_status -ne $finalReleaseStatus) {
        $verifiedRelease = Set-ReleaseStatus -Status $finalReleaseStatus
        Write-Host "Promoted GitCode Release to status '$finalReleaseStatus': $TagName"
    }

    $publishedRelease = Get-ReleaseByTag $TagName
    if ([string] $publishedRelease.release_status -ne $finalReleaseStatus) {
        throw "GitCode Release final status is not '$finalReleaseStatus'."
    }
    $missingAfterPublish = @($requiredNames | Where-Object {
        $_ -notin (Get-AssetNames $publishedRelease)
    })
    if ($missingAfterPublish.Count -gt 0) {
        throw "GitCode Release lost assets during publication: $($missingAfterPublish -join ', ')"
    }
    Write-Host "GitCode Release is ready: $TagName"
}
finally {
    $expectedPrefix = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
    $resolvedManifestDirectory = [IO.Path]::GetFullPath($manifestDirectory)
    if ($resolvedManifestDirectory.StartsWith($expectedPrefix, [StringComparison]::OrdinalIgnoreCase) -and
        [IO.Path]::GetFileName($resolvedManifestDirectory) -match '^BoyRecogGitCodePublisher-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $resolvedManifestDirectory -Recurse -Force -ErrorAction SilentlyContinue
    }
}
