# GitForge 构建脚本（Windows + MSVC + Ninja）
# 用法：在 PowerShell 中执行  .\build.ps1
# 首次运行会自动下载 libgit2 与 WebView2 SDK 到 third_party/。
$ErrorActionPreference = "Continue"
$ProgressPreference = "SilentlyContinue"

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root
$tp = Join-Path $root "third_party"

# ---------------------------------------------------------------------------
# 1. 依赖引导：libgit2 源码
# ---------------------------------------------------------------------------
if (-not (Test-Path (Join-Path $tp "libgit2\include\git2.h"))) {
    Write-Host ">>> downloading libgit2 v1.9.1..."
    $zip = Join-Path $tp "libgit2.zip"
    Invoke-WebRequest -Uri "https://codeload.github.com/libgit2/libgit2/zip/refs/tags/v1.9.1" -OutFile $zip -UseBasicParsing
    Expand-Archive -Path $zip -DestinationPath $tp -Force
    $src = Join-Path $tp "libgit2-1.9.1"
    if (Test-Path (Join-Path $tp "libgit2")) { Remove-Item (Join-Path $tp "libgit2") -Recurse -Force -Confirm:$false }
    Rename-Item $src (Join-Path $tp "libgit2")
    Remove-Item $zip -Force -Confirm:$false
}

# ---------------------------------------------------------------------------
# 2. 依赖引导：WebView2 SDK（NuGet 包）
# ---------------------------------------------------------------------------
if (-not (Test-Path (Join-Path $tp "webview2-sdk\build\native\include\WebView2.h"))) {
    Write-Host ">>> downloading WebView2 SDK..."
    $nupkg = Join-Path $tp "webview2.nupkg"
    $zip = Join-Path $tp "webview2.zip"
    Invoke-WebRequest -Uri "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2" -OutFile $nupkg -UseBasicParsing
    Copy-Item $nupkg $zip -Force
    Expand-Archive -Path $zip -DestinationPath (Join-Path $tp "webview2-sdk") -Force
    Remove-Item $nupkg, $zip -Force -Confirm:$false
}

# ---------------------------------------------------------------------------
# 3. 定位工具链
# ---------------------------------------------------------------------------
$vsBase = "D:\VisualStudio\2022"
if (-not (Test-Path $vsBase)) { throw "未找到 VS2022，请修改 build.ps1 中的 vsBase 路径" }
$msvcDir = Join-Path $vsBase "VC\Tools\MSVC"
$msvc = (Get-ChildItem $msvcDir -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName
$sdk = "D:\Windows Kits\10"
if (-not (Test-Path $sdk)) { throw "未找到 Windows SDK，请修改 build.ps1 中的 sdk 路径" }
$sdkVer = (Get-ChildItem (Join-Path $sdk "Include") -Directory | Sort-Object Name -Descending | Select-Object -First 1).Name
$ninja = Join-Path $vsBase "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"

$env:PATH = "$msvc\bin\Hostx64\x64;$sdk\bin\$sdkVer\x64;$ninja;$env:PATH"
$env:INCLUDE = "$msvc\include;$sdk\Include\$sdkVer\ucrt;$sdk\Include\$sdkVer\um;$sdk\Include\$sdkVer\shared;$sdk\Include\$sdkVer\winrt"
$env:LIB = "$msvc\lib\x64;$sdk\Lib\$sdkVer\ucrt\x64;$sdk\Lib\$sdkVer\um\x64"

Write-Host "MSVC : $msvc"
Write-Host "SDK  : $sdkVer"

# ---------------------------------------------------------------------------
# 4. 配置 + 编译
# ---------------------------------------------------------------------------
if (-not (Test-Path "build\build.ninja")) {
    Write-Host ">>> configuring..."
    $rcExe = ($sdk + "\bin\$sdkVer\x64\rc.exe") -replace '\\','/'
    $mtExe = ($sdk + "\bin\$sdkVer\x64\mt.exe") -replace '\\','/'
    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
        "-DCMAKE_RC_COMPILER=$rcExe" "-DCMAKE_MT=$mtExe"
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }
}

Write-Host ">>> building..."
cmake --build build
if ($LASTEXITCODE -ne 0) { throw "build failed" }

Write-Host ">>> done, output: build\out\GitForge.exe"
