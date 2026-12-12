# build.ps1 - putty-cn build helper (MSYS2 MinGW-w64 + CMake + Ninja).
# Encapsulates the known pitfalls:
#   1. Git Bash's MSYS-style PATH makes native cc1.exe fail silently
#      (missing libmpfr-6.dll); we set a Windows-style PATH first.
#   2. ninja does not track version.h as a dependency of .rc files;
#      use -CleanRc whenever the version string changes.
# Full release process: reports/2026-11-01-发布v0.85-cn3.md

param(
    [string[]]$Targets = @("putty"),
    [switch]$CleanRc,
    [switch]$VersionOnly,
    [string]$BuildDir = (Join-Path $PSScriptRoot "src\build")
)

$ErrorActionPreference = "Stop"

# cn: 版本号从 src\version.h 读取，并校验三处表示一致。
function Get-TextVer {
    $vh = Join-Path $PSScriptRoot "src\version.h"
    $textMatch = Select-String -Path $vh -Pattern '#define\s+TEXTVER\s+"([^"]+)"'
    $sshMatch = Select-String -Path $vh -Pattern '#define\s+SSHVER\s+"([^"]+)"'
    $binaryMatch = Select-String -Path $vh -Pattern '#define\s+BINARY_VERSION\s+([0-9, ]+)'
    if (-not ($textMatch -and $sshMatch -and $binaryMatch)) {
        throw "version.h 必须同时定义 TEXTVER、SSHVER 和 BINARY_VERSION"
    }

    $text = $textMatch.Matches[0].Groups[1].Value
    if ($text -notmatch '^cn\d+\.\d+\.\d+$') {
        throw "TEXTVER 格式应为 cnX.Y.NNN，实际为 $text"
    }

    $ssh = $sshMatch.Matches[0].Groups[1].Value
    $expectedSsh = "-CN" + $text.Substring(2)
    if ($ssh -ne $expectedSsh) {
        throw "SSHVER 应为 $expectedSsh，实际为 $ssh"
    }

    $parts = $text.Substring(2).Split('.')
    $expectedBinary = "$($parts[0]),$($parts[1]),$([int]$parts[2]),0"
    $binary = ($binaryMatch.Matches[0].Groups[1].Value -replace '\s', '')
    if ($binary -ne $expectedBinary) {
        throw "BINARY_VERSION 应为 $expectedBinary，实际为 $binary"
    }

    return $text
}

$TextVer = Get-TextVer
if ($VersionOnly) {
    Write-Output $TextVer
    exit 0
}

$Ninja = "C:\msys64\mingw64\bin\ninja.exe"
if (-not (Test-Path $Ninja)) {
    throw "ninja.exe not found at $Ninja. Install MSYS2 (mingw-w64-x86_64-ninja)."
}

$cache = Join-Path $BuildDir "CMakeCache.txt"
if (-not (Test-Path $cache)) {
    Write-Host "CMakeCache.txt not found in $BuildDir."
    Write-Host "Configure first, e.g.:"
    Write-Host "  cd src; cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -B build"
    throw "Build directory not configured."
}

if ($CleanRc) {
    Get-ChildItem -Path $BuildDir -Recurse -Filter *.rc.obj -ErrorAction SilentlyContinue |
        ForEach-Object {
            Remove-Item $_.FullName -Force
            Write-Host "Removed $($_.FullName)"
        }
}

# Build with a Windows-style PATH (pitfall 1).
$env:PATH = "C:\msys64\mingw64\bin;C:\Program Files\Git\cmd;C:\Windows\System32;C:\Windows"
& $Ninja -C $BuildDir @Targets
if ($LASTEXITCODE -ne 0) {
    throw "ninja failed with exit code $LASTEXITCODE"
}

# cn: 构建成功后把 putty.exe 同步到 dist\（2026-11-14 主人指示：
# dist 与 build 永远保持一致，发版直接从 dist 取，不再人工拷贝）。
# 仅当本次目标里包含 putty 时才同步，pterm 等其它目标不受影响。
if ($Targets -contains "putty") {
    $exe = Join-Path $BuildDir "putty.exe"
    $distDir = Join-Path $PSScriptRoot "dist"
    if (-not (Test-Path $distDir)) {
        New-Item -ItemType Directory -Path $distDir | Out-Null
    }
    Copy-Item $exe (Join-Path $distDir "putty.exe") -Force
    Write-Host "Synced to dist\putty.exe"
}

Write-Host ""
Write-Host "Build OK: $($Targets -join ', ')"

Write-Host $TextVer
