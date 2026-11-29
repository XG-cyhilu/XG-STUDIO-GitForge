# GitForge 一键构建脚本
# 用法：.\build.ps1            正常构建（Release）
#       .\build.ps1 -Clean     清空 build 目录后重新构建
#       .\build.ps1 -Deps      仅下载依赖不编译

param(
    [switch]$Clean,
    [switch]$Deps,
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root

$thirdParty = Join-Path $root "third_party"
$downloads = Join-Path $thirdParty "downloads"
New-Item -ItemType Directory -Force -Path $thirdParty, $downloads | Out-Null

function Write-Step($text) { Write-Host "==> $text" -ForegroundColor Cyan }

function Download-File($url, $outFile, $label) {
    if (Test-Path $outFile) { Write-Host "    已存在：$label"; return }
    Write-Host "    下载：$label"
    Invoke-WebRequest -Uri $url -OutFile $outFile -UseBasicParsing
}

# ---------- 1. nlohmann/json ----------
function Get-JsonHeader {
    $target = Join-Path $thirdParty "nlohmann\json.hpp"
    if (Test-Path $target) { return }
    New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
    $urls = @(
        "https://cdn.jsdelivr.net/gh/nlohmann/json@v3.11.3/single_include/nlohmann/json.hpp",
        "https://gitee.com/mirrors/nlohmann-json/raw/develop/single_include/nlohmann/json.hpp"
    )
    $ok = $false
    foreach ($url in $urls) {
        try {
            Invoke-WebRequest -Uri $url -OutFile $target -UseBasicParsing -TimeoutSec 60
            $ok = $true; break
        } catch { }
    }
    if (-not $ok) { throw "无法下载 nlohmann/json 头文件，请检查网络。" }
}

# ---------- 2. WebView2 SDK ----------
function Get-WebView2Sdk {
    $target = Join-Path $thirdParty "webview2\build\native\include\WebView2.h"
    if (Test-Path $target) { return }

    Write-Step "获取 WebView2 SDK"
    $index = (Invoke-WebRequest -Uri "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/index.json" -UseBasicParsing).Content | ConvertFrom-Json
    $version = ($index.versions | Where-Object { $_ -notmatch "-" } | Select-Object -Last 1)
    $zip = Join-Path $downloads "webview2.zip"
    Download-File "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/$version/microsoft.web.webview2.$version.nupkg" $zip "WebView2 SDK $version"
    $dest = Join-Path $thirdParty "webview2"
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
    Expand-Archive -LiteralPath $zip -DestinationPath $dest -Force
}

# ---------- 3. libgit2 ----------
function Get-Libgit2 {
    $target = Join-Path $thirdParty "libgit2\CMakeLists.txt"
    if (Test-Path $target) { return }

    Write-Step "获取 libgit2 源码"
    $tgz = Join-Path $downloads "libgit2.tar.gz"
    Download-File "https://codeload.github.com/libgit2/libgit2/tar.gz/refs/tags/v1.9.1" $tgz "libgit2 v1.9.1"

    $extract = Join-Path $downloads "libgit2-extract"
    if (Test-Path $extract) { Remove-Item -Recurse -Force $extract }
    New-Item -ItemType Directory -Force -Path $extract | Out-Null

    # 跳过 tests 目录（其中的符号链接会让 Windows tar 报错）
    & tar --exclude="libgit2-1.9.1/tests/*" --exclude="libgit2-1.9.1/docs/*" `
        --exclude="libgit2-1.9.1/examples/*" -xzf $tgz -C $extract 2>$null

    $src = Join-Path $extract "libgit2-1.9.1"
    if (-not (Test-Path (Join-Path $src "CMakeLists.txt"))) { throw "libgit2 解压失败" }
    Move-Item $src (Join-Path $thirdParty "libgit2")
}

Write-Step "检查依赖"
Get-JsonHeader
Get-WebView2Sdk
Get-Libgit2

if ($Deps) { Write-Host "依赖已准备完毕。"; exit 0 }

# ---------- 4. 配置 ----------
if ($Clean -and (Test-Path "build")) { Remove-Item -Recurse -Force "build" }

$vsPath = "D:\VisualStudio\2022"
$cmakeConfigure = @(
    "-S", ".", "-B", "build",
    "-G", "Visual Studio 17 2022",
    "-A", "x64"
)
if (Test-Path $vsPath) { $cmakeConfigure += "-DCMAKE_GENERATOR_INSTANCE=$vsPath" }

Write-Step "配置 CMake"
& cmake @cmakeConfigure
if ($LASTEXITCODE -ne 0) { throw "CMake 配置失败" }

Write-Step "编译（$Configuration）"
& cmake --build build --config $Configuration --parallel
if ($LASTEXITCODE -ne 0) { throw "编译失败" }

$exe = Join-Path $root "build\out\GitForge.exe"
if (-not (Test-Path $exe)) { throw "未找到产物 build\out\GitForge.exe" }

Write-Host ""
Write-Host "构建成功：$exe" -ForegroundColor Green
