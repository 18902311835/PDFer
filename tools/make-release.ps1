# PDFer 发行包打包脚本（由 tools\make-release.bat 调用）。
#
# 输出 dist\PDFer-<version>\（运行时包，不含源代码）：
#   PDFer.exe            程序本体
#   pdf.ico / app.ico     文件类型图标（注册表 DefaultIcon 引用 pdf.ico）
#   README.md PROFESSIONAL_REVIEW.md THIRD_PARTY.md COPYRIGHT.md LICENSE.txt user-guide.zh_CN.html
#   SOURCE-INFO.txt       源码获取说明
#   tessdata/             OCR 构建所需的中文和英文模型
#   pdfer-*.txt        构建版本、功能和源码指纹
#   SHA256SUMS.txt        逐文件校验值
#
# 源码单独发布。加 -WithSource 时会在 dist\ 根目录额外生成（不入运行时包）：
#   PDFer-<version>-source.zip   本工程源码、构建脚本与测试
#   MuPDF-1.27.2-source.zip       MuPDF 及其 thirdparty 依赖源码
#   *.sha256                      对应校验值
#
# 公开发行候选包通过 -NoticesDir 接收 collect-notices.py 生成的许可目录。
# 正式压缩、原生验收及源码核对步骤见 docs/RELEASE.md。

param(
    [string]$ExePath = "",
    [string]$MuPdfDir = $env:MUPDF_DIR,
    [string]$CMakePath = "",
    [string]$QtPrefix = $env:QT_PREFIX,
    [string]$PythonPath = "",
    [string]$NoticesDir = "",
    [switch]$WithSource,
    [switch]$SkipMuPdfSource
)

$ErrorActionPreference = "Stop"

$ProjectDir = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $ProjectDir "build\windows-msvc-x64"
if (-not $CMakePath) {
    if ($env:CMAKE_BIN) {
        $CMakePath = Join-Path $env:CMAKE_BIN "cmake.exe"
    } elseif (Get-Command cmake -CommandType Application -ErrorAction SilentlyContinue) {
        $CMakePath = (Get-Command cmake -CommandType Application).Source
    } else {
        $CMakePath = "E:\QT\Tools\CMake_64\bin\cmake.exe"
    }
}
if (-not (Test-Path -LiteralPath $CMakePath -PathType Leaf)) {
    throw "找不到 CMake；设置 CMAKE_BIN 或使用 -CMakePath 指定 cmake.exe。"
}

if (-not $ExePath) {
    $ExePath = Join-Path $BuildDir "PDFer.exe"
}
if (-not (Test-Path -LiteralPath $ExePath)) {
    throw "找不到 PDFer.exe：$ExePath`n请先运行 bld.bat，或用 -ExePath 指定路径。"
}

$ExePath = (Resolve-Path -LiteralPath $ExePath).Path
$ExeDir = Split-Path -Parent $ExePath
$VersionFile = Join-Path $ExeDir "pdfer-version.txt"
if (-not (Test-Path -LiteralPath $VersionFile)) {
    $VersionFile = Join-Path (Split-Path -Parent $ExeDir) "pdfer-version.txt"
}
if (-not (Test-Path -LiteralPath $VersionFile)) {
    throw "找不到此构建的 pdfer-version.txt。请使用 bld.bat 构建后重新打包。"
}
$Version = (Get-Content -LiteralPath $VersionFile -Raw).Trim()
if ($Version -notmatch '^\d+\.\d+\.\d+(-rc\d+)?$') {
    throw "构建版本号无效：$Version"
}

$MetadataDir = Split-Path -Parent $VersionFile
$FeatureFile = Join-Path $MetadataDir "pdfer-features.txt"
$FingerprintFile = Join-Path $MetadataDir "pdfer-source-sha256.txt"
$features = ConvertFrom-StringData (Get-Content -LiteralPath $FeatureFile -Raw)
if ($features.mupdf -notin @("ON", "OFF") -or
    $features.ocr -notin @("TRUE", "FALSE") -or $features.qt_static -notin @("TRUE", "FALSE")) {
    throw "缺少有效的构建功能元数据。"
}
$binaryVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo((Resolve-Path -LiteralPath $ExePath).Path).ProductVersion
if ($binaryVersion -ne $Version) { throw "EXE 版本与构建元数据不一致，请重新构建。" }
$checkFile = Join-Path ([IO.Path]::GetTempPath()) ("pdfer-source-" + [Guid]::NewGuid().ToString("N"))
try {
    & $CMakePath "-DPDFER_DIGEST_SOURCE_DIR=$ProjectDir" "-DPDFER_DIGEST_OUTPUT=$checkFile" -P (Join-Path $ProjectDir "cmake\pdfer-source-fingerprint.cmake")
    if ($LASTEXITCODE -ne 0) { throw "源码指纹计算失败。" }
    if ((Get-Content -LiteralPath $checkFile -Raw).Trim() -ne
        (Get-Content -LiteralPath $FingerprintFile -Raw).Trim()) {
        throw "源码与配置指纹不一致，请先运行 bld.bat 再打包。"
    }
} finally {
    if (Test-Path -LiteralPath $checkFile) { Remove-Item -LiteralPath $checkFile -Force }
}

$DistRoot = Join-Path $ProjectDir "dist"
$FinalDist = Join-Path $DistRoot "PDFer-$Version"
$Dist = Join-Path $DistRoot (".PDFer-$Version-" + [Guid]::NewGuid().ToString("N"))
$SourceStage = "$Dist-source"

Write-Host "[INFO] Version : $Version"
Write-Host "[INFO] Exe     : $ExePath"
Write-Host "[INFO] Output  : $Dist"

New-Item -ItemType Directory -Path $Dist -Force | Out-Null
try {

# --- 程序与文档 ---
Copy-Item -LiteralPath $ExePath -Destination (Join-Path $Dist "PDFer.exe")
Copy-Item -LiteralPath $VersionFile, $FeatureFile, $FingerprintFile -Destination $Dist
if ($features.ocr -eq "TRUE") {
    Copy-Item -LiteralPath (Join-Path $ProjectDir "resources\tessdata") -Destination $Dist -Recurse
}
$CliPath = Join-Path $ExeDir "pdfer_pdf2md.exe"
if ($features.mupdf -eq "ON") {
    if (-not (Test-Path -LiteralPath $CliPath)) { throw "缺少与此构建匹配的 pdfer_pdf2md.exe。" }
    Copy-Item $CliPath $Dist
    Copy-Item (Join-Path $ProjectDir "tools\pdf_roundtrip.py") $Dist
    Copy-Item (Join-Path $ProjectDir "tools\verify_fidelity.py") $Dist
    Copy-Item (Join-Path $ProjectDir "tools\pdfer_document.py") $Dist
}
foreach ($guide in @("user-guide.zh_CN.html", "user-guide.en.html")) {
    Copy-Item -LiteralPath (Join-Path $ProjectDir "resources\help\$guide") -Destination $Dist
}
Copy-Item -LiteralPath (Join-Path $ProjectDir "docs") -Destination $Dist -Recurse
Copy-Item (Join-Path $ProjectDir "licenses") $Dist -Recurse
if ($NoticesDir) {
    if (-not (Test-Path -LiteralPath (Join-Path $NoticesDir "NOTICE-MANIFEST.json") -PathType Leaf)) {
        throw "第三方许可目录缺少 NOTICE-MANIFEST.json。"
    }
    Copy-Item -LiteralPath $NoticesDir -Destination (Join-Path $Dist "THIRD-PARTY-NOTICES") -Recurse
}
foreach ($name in @("README.md", "README.en.md", "CHANGELOG.md", "RELEASE-VALIDATION.md",
    "RELEASE-VALIDATION.en.md", "PROFESSIONAL_REVIEW.md", "THIRD_PARTY.md", "THIRD_PARTY.en.md",
    "COPYRIGHT.md", "COPYRIGHT.en.md", "CONTRIBUTING.md", "CONTRIBUTING.en.md",
    "SECURITY.md", "SECURITY.en.md", "LICENSE.txt")) {
    $path = Join-Path $ProjectDir $name
    if (Test-Path $path) {
        Copy-Item $path $Dist
    }
}
foreach ($name in @("pdf.ico", "app.ico")) {
    $path = Join-Path $ProjectDir "resources\$name"
    if (Test-Path $path) {
        Copy-Item $path $Dist
    }
}

# Shared Qt builds need their actual runtime and platform plugins.
if ($features.qt_static -eq "FALSE") {
    if (-not $QtPrefix) { $QtPrefix = $env:QT_ROOT_DIR }
    if ($QtPrefix) {
        $deploy = Join-Path $QtPrefix "bin\windeployqt.exe"
    } else {
        $command = Get-Command windeployqt -CommandType Application -ErrorAction SilentlyContinue
        if (-not $command) { throw "动态 Qt 打包需要 -QtPrefix 或 PATH 中的 windeployqt。" }
        $deploy = $command.Source
    }
    if (-not (Test-Path -LiteralPath $deploy)) { throw "找不到 $deploy" }
    & $deploy --release --compiler-runtime --no-translations --dir $Dist (Join-Path $Dist "PDFer.exe")
    if ($LASTEXITCODE -ne 0) { throw "windeployqt 部署阅读器失败。" }
    if ($features.mupdf -eq "ON") {
        & $deploy --release --compiler-runtime --no-translations --dir $Dist (Join-Path $Dist "pdfer_pdf2md.exe")
        if ($LASTEXITCODE -ne 0) { throw "windeployqt 部署转换器失败。" }
    }
}

# --- 源码与许可说明 ---
$sourceInfo = @"
PDFer $Version 发行包 · 源码与第三方许可说明

本工程以 AGPL v3 发布。本运行时包只含程序与文档，不包含源代码；
对应源码在同一 Release 中单独提供。

对应源码获取方式：
  - 本工程源码（READER\、OCR\、EDIT\、cmake\、resources\、tests\、tools\、
    CMakeLists.txt、bld.bat，以及 README / THIRD_PARTY / LICENSE）：
      Release 附件 PDFer-$Version-source.zip
      发布者应在发布页面提供同版本源码附件的实际下载地址。
  - MuPDF 1.27.2 完整源码（含 thirdparty\ 下的 freetype、zlib、
    libjpeg、openjpeg、jbig2dec、lcms2、brotli 等依赖）：
      Release 附件 MuPDF-1.27.2-source.zip
      官方完整源码归档与固定校验值见 THIRD_PARTY.md。

本包的 Qt 链接方式记录于 pdfer-features.txt。静态构建的重链接脚本随源码提供。
正式发行前须按实际许可证
补齐并验证重链接材料。

其余组件的源码 / 许可文本位置：
  Qt $($features.qt_version)      模块许可与链接形态见 THIRD_PARTY.md 和 pdfer-features.txt
  PDFium         BSD-3-Clause             https://pdfium.googlesource.com/pdfium/
  qtbase_zh_CN.qm    从 resources/i18n/qtbase_zh_CN.ts 构建，源文件版本见 THIRD_PARTY.md

逐项依赖、版本与许可见 THIRD_PARTY.md。

重新构建：
  1. 解压本工程的源码包；
  2. 准备 Visual Studio 2022 x64、CMake、Ninja、静态 Qt 6（含 Qt PDF），
     以及 MuPDF 1.27.2 源码树；
  3. 设置 QT_PREFIX / MUPDF_DIR，运行 bld.bat。

本文件与 SHA256SUMS.txt 由 tools\make-release.bat 生成。

PDFer $Version — Corresponding Source and Third-Party Licenses
PDFer is distributed under GNU AGPL v3. Obtain the matching PDFer and
dependency source archives from the same release page as the binary package.
For this build, see pdfer-features.txt and pdfer-source-sha256.txt.
See THIRD_PARTY.en.md and docs/RELEASE.en.md for notices, source provenance,
and build or relinking instructions. See docs/RELEASE-RECORD.md for the
release inventory and validation record.
"@
$configuredSource = Join-Path $MetadataDir "pdfer-source-info.txt"
if (Test-Path -LiteralPath $configuredSource -PathType Leaf) {
    $sourceInfo += "`r`n`r`n" + (Get-Content -LiteralPath $configuredSource -Raw -Encoding UTF8)
}
Set-Content -Path (Join-Path $Dist "SOURCE-INFO.txt") -Value $sourceInfo -Encoding UTF8

# --- 校验值 ---
Write-Host "[INFO] Writing SHA256SUMS.txt ..."
$sums = Get-ChildItem $Dist -Recurse -File |
    Where-Object { $_.FullName -ne (Join-Path $Dist "SHA256SUMS.txt") } |
    Sort-Object FullName |
    ForEach-Object {
        $hash = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        $relative = $_.FullName.Substring($Dist.Length + 1).Replace('\', '/')
        "$hash  $relative"
    }
Set-Content -Path (Join-Path $Dist "SHA256SUMS.txt") -Value $sums -Encoding UTF8

# A failed smoke test never replaces an existing validated runtime directory.
& (Join-Path $PSScriptRoot "check-installed-windows.ps1") -PackageDir $Dist -ExpectedVersion $Version
# --- 源码包：单独发布，不放进运行时目录 ---
$projectZip = $null
$mupdfZip = $null

if ($WithSource) {
    New-Item -ItemType Directory -Path $SourceStage | Out-Null
    $pythonArgs = @()
    if (-not $PythonPath) {
        $python = Get-Command py.exe, python.exe -CommandType Application -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if (-not $python) { throw "生成源码包需要 Python；请安装 Python 3 或指定 -PythonPath。" }
        $PythonPath = $python.Source
    }
    if ([IO.Path]::GetFileName($PythonPath) -ieq "py.exe") { $pythonArgs += "-3" }
    Write-Host "[INFO] Packaging project source ..."
    $pythonArgs += @(
        (Join-Path $PSScriptRoot "make-source.py"),
        "--version", $Version, "--out", $SourceStage,
        "--build-fingerprint", $FingerprintFile, "--cmake", $CMakePath
    )
    & $PythonPath @pythonArgs
    if ($LASTEXITCODE -ne 0) { throw "源码归档生成或指纹核对失败。" }

    $mupdfSource = $null
    if ($MuPdfDir) {
        $candidate = Join-Path $MuPdfDir "source\fitz\noto.c"
        if (Test-Path $candidate) {
            $mupdfSource = $MuPdfDir
        }
    }

    if ($features.mupdf -eq "ON" -and $mupdfSource -and -not $SkipMuPdfSource) {
        $mupdfZip = Join-Path $SourceStage "MuPDF-1.27.2-source.zip"
        Write-Host "[INFO] Packaging MuPDF source ($mupdfSource) ..."

        # 源码树里常有 VS 的中间产物（platform\win32\x64、Release 等，动辄数 GB），
        # 先复制到临时目录并排除构建输出，再压缩，避免把几 GB 的 .obj 打进源码包。
        $stage = Join-Path ([System.IO.Path]::GetTempPath()) ("pdfer-mupdf-src-" + [Guid]::NewGuid().ToString("N"))
        $stageTree = Join-Path $stage "mupdf-1.27.2-source"
        if (Test-Path $stage) {
            Remove-Item -Recurse -Force $stage
        }
        New-Item -ItemType Directory -Path $stage -Force | Out-Null

        try {
        robocopy $mupdfSource $stageTree /E /NFL /NDL /NJH /NJS /NP `
            /XD ".git" "x64" "Release" "Releasex64" "Debug" `
            /XF "*.user" "*.obj" "*.lib" "*.pdb" "*.ilk" "*.idb" | Out-Null

        if ($LASTEXITCODE -ge 8) {
            throw "复制 MuPDF 源码失败（robocopy 退出码 $LASTEXITCODE）。"
        }

        Compress-Archive -LiteralPath $stageTree -DestinationPath $mupdfZip -CompressionLevel Optimal -Force
        } finally {
            Remove-Item -LiteralPath $stage -Recurse -Force
        }
    } elseif ($features.mupdf -eq "ON" -and -not $SkipMuPdfSource) {
        throw "未找到 MuPDF 源码树；设置 MUPDF_DIR，或在已单独准备对应源码时显式使用 -SkipMuPdfSource。"
    }

    if ($mupdfZip) {
        $hash = (Get-FileHash -LiteralPath $mupdfZip -Algorithm SHA256).Hash.ToLowerInvariant()
        $fileName = Split-Path $mupdfZip -Leaf
        Set-Content -LiteralPath "$mupdfZip.sha256" -Value "$hash  $fileName" -Encoding ASCII
    }
} else {
    Write-Host "[INFO] 跳过源码包（运行时包不含代码；需要时加 -WithSource）"
}

if ($WithSource) {
    Get-ChildItem -LiteralPath $SourceStage -File | ForEach-Object {
        Move-Item -LiteralPath $_.FullName -Destination $DistRoot -Force
    }
}

$backup = "$FinalDist.previous-" + [Guid]::NewGuid().ToString("N")
if (Test-Path -LiteralPath $FinalDist) { Move-Item -LiteralPath $FinalDist -Destination $backup }
try {
    Move-Item -LiteralPath $Dist -Destination $FinalDist
} catch {
    if (Test-Path -LiteralPath $backup) { Move-Item -LiteralPath $backup -Destination $FinalDist }
    throw
}
$Dist = $FinalDist
if (Test-Path -LiteralPath $backup) { Remove-Item -LiteralPath $backup -Recurse -Force }
Write-Host ""
Write-Host "[DONE] Release folder: $Dist"
Get-ChildItem $Dist | Select-Object Name, Length | Format-Table -AutoSize

if ($WithSource) {
    Get-ChildItem $DistRoot -Filter "*.zip" |
        Where-Object { $_.Name -like "*-source.zip" } |
        Select-Object Name, @{N='MB';E={[math]::Round($_.Length / 1MB, 1)}} |
        Format-Table -AutoSize
}

} finally {
    if (Test-Path -LiteralPath $SourceStage) { Remove-Item -LiteralPath $SourceStage -Recurse -Force }
    if ($Dist -ne $FinalDist -and (Test-Path -LiteralPath $Dist)) {
        Remove-Item -LiteralPath $Dist -Recurse -Force
    }
}
