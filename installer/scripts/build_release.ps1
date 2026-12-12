# ==============================================================================
# @file        build_release.ps1
# @brief       QuickClip Release 一键构建、静态依赖审计、符号分离与安装包打包脚本
# @author      MumeTrace
# @date        2026-12-12
# ==============================================================================

[CmdletBinding()]
param(
    [switch]$SkipBuild,
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$BuildDir = Join-Path $RepoRoot "build\vs2022-x64"
$ReleaseDir = Join-Path $BuildDir "Release"
$DistDir = Join-Path $RepoRoot "dist"
$SymbolsDir = Join-Path $DistDir "symbols"
$PortableStageDir = Join-Path $DistDir "stage-portable"

# 从 CMakeLists.txt 读取当前软件版本号
$cmakeContent = Get-Content (Join-Path $RepoRoot "CMakeLists.txt") -Raw
if ($cmakeContent -match 'VERSION\s+(\d+\.\d+\.\d+)') {
    $Version = $Matches[1]
} else {
    throw "Unable to parse project VERSION from CMakeLists.txt"
}

Write-Host "[QuickClip Release] Version: v$Version" -ForegroundColor Cyan

# 1. 配置与编译 Release x64（单节点无复用防止 MSBuild 进程残留）
if (-not $SkipBuild) {
    Stop-Process -Name QuickClip -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 200

    & cmake --preset vs2022-x64
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }

    $msbuild = "C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\amd64\MSBuild.exe"
    if (-not (Test-Path $msbuild)) {
        $msbuild = (Get-Command msbuild.exe -ErrorAction Stop).Source
    }

    & $msbuild (Join-Path $BuildDir "ALL_BUILD.vcxproj") /p:Configuration=Release /p:Platform=x64 /m:1 /nr:false /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "MSBuild Release failed ($LASTEXITCODE)" }
}

# 2. 运行全量 Release CTest 回归验证
if (-not $SkipTests) {
    & ctest --test-dir $BuildDir -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "Release CTest regression failed ($LASTEXITCODE)" }
}

$ExePath = Join-Path $ReleaseDir "QuickClip.exe"
$PdbPath = Join-Path $ReleaseDir "QuickClip.pdb"
if (-not (Test-Path $ExePath)) {
    throw "Release executable not found: $ExePath"
}

# 3. 审计可执行文件依赖：确保静态链接运行库，不依赖 VCRUNTIME140 / MSVCP140 等第三方 DLL
$dumpbin = Get-ChildItem "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC" -Filter "dumpbin.exe" -Recurse -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match 'Hostx64\\x64\\dumpbin\.exe$' } |
    Select-Object -First 1 -ExpandProperty FullName

if ($dumpbin) {
    $depsOutput = & $dumpbin /dependents $ExePath
    $dllLines = $depsOutput | Where-Object { $_ -match '^\s+[A-Za-z0-9._-]+\.dll\s*$' } | ForEach-Object { $_.Trim() }
    Write-Host "[QuickClip Release] Runtime DLL imports:" -ForegroundColor Yellow
    $dllLines | ForEach-Object { Write-Host "  - $_" }

    $forbidden = $dllLines | Where-Object { $_ -match '^(VCRUNTIME|MSVCP|UCRTBASE|CONCRT|API-MS-WIN-CRT)' }
    if ($forbidden) {
        throw "Detected unexpected external CRT DLL imports (expected static /MT): $($forbidden -join ', ')"
    }
    Write-Host "[QuickClip Release] Static CRT audit PASSED (zero VC++ Redist DLL dependencies)." -ForegroundColor Green
} else {
    Write-Warning "dumpbin.exe not found; skipped DLL import audit."
}

# 4. 校验嵌入版本信息
$verInfo = (Get-Item $ExePath).VersionInfo
Write-Host "[QuickClip Release] Embedded VersionInfo: Product=$($verInfo.ProductName), FileVersion=$($verInfo.FileVersion)"

# 5. 分离调试符号（PDB 不进入用户分发包）并打包绿色便携版 ZIP
New-Item -ItemType Directory -Force -Path $DistDir, $SymbolsDir | Out-Null
if (Test-Path $PdbPath) {
    Copy-Item -Path $PdbPath -Destination (Join-Path $SymbolsDir "QuickClip-v$Version-x64.pdb") -Force
}

if (Test-Path $PortableStageDir) {
    Remove-Item -Path $PortableStageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $PortableStageDir | Out-Null
Copy-Item -Path $ExePath -Destination (Join-Path $PortableStageDir "QuickClip.exe") -Force
Copy-Item -Path (Join-Path $RepoRoot "README.md") -Destination (Join-Path $PortableStageDir "README.md") -Force

$PortableZip = Join-Path $DistDir "QuickClip-v$Version-x64-portable.zip"
if (Test-Path $PortableZip) {
    Remove-Item -Path $PortableZip -Force
}
Compress-Archive -Path (Join-Path $PortableStageDir "*") -DestinationPath $PortableZip -CompressionLevel Optimal
Remove-Item -Path $PortableStageDir -Recurse -Force

# 6. 若本机已安装 Inno Setup 6，则自动编译正式 Windows 安装包 QuickClip-Setup-v<ver>-x64.exe
$isccCandidates = @(
    "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
    "C:\Program Files\Inno Setup 6\ISCC.exe",
    "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
)
$iscc = $isccCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) {
    $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($cmd) { $iscc = $cmd.Source }
}

$SetupExe = Join-Path $DistDir "QuickClip-Setup-v$Version-x64.exe"
if ($iscc) {
    Write-Host "[QuickClip Release] Compiling Inno Setup installer via $iscc ..." -ForegroundColor Cyan
    & $iscc "/DAppVersion=$Version" (Join-Path $RepoRoot "installer\QuickClip.iss")
    if ($LASTEXITCODE -ne 0) { throw "Inno Setup ISCC failed ($LASTEXITCODE)" }
} else {
    Write-Warning "Inno Setup 6 (ISCC.exe) is not installed on this machine; installer script is ready at installer\QuickClip.iss."
}

# 7. 生成交付产物 SHA-256 校验清单
$artifacts = @()
if (Test-Path $PortableZip) { $artifacts += Get-Item $PortableZip }
if (Test-Path $SetupExe) { $artifacts += Get-Item $SetupExe }
$pdbArchived = Join-Path $SymbolsDir "QuickClip-v$Version-x64.pdb"
if (Test-Path $pdbArchived) { $artifacts += Get-Item $pdbArchived }

$shaLines = @("# QuickClip v$Version Release SHA-256 Checksums")
foreach ($file in $artifacts) {
    $hash = (Get-FileHash -Path $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $rel = $file.FullName.Substring($DistDir.Length + 1).Replace('\', '/')
    $shaLines += "$hash  $rel"
}
$ShaFile = Join-Path $DistDir "SHA256SUMS.txt"
Set-Content -Path $ShaFile -Value $shaLines -Encoding UTF8

Write-Host "[QuickClip Release] Packaging finished:" -ForegroundColor Green
$shaLines | ForEach-Object { Write-Host "  $_" }
