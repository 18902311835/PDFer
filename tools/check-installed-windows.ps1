# Validate the packaged executables, not the development-tree test binaries.
param(
    [Parameter(Mandatory = $true)][string]$PackageDir,
    [Parameter(Mandatory = $true)][string]$ExpectedVersion,
    [string]$FixturesDir = (Join-Path (Split-Path -Parent $PSScriptRoot) "tests\data")
)
$ErrorActionPreference = "Stop"
$PackageDir = (Resolve-Path -LiteralPath $PackageDir).Path
$features = ConvertFrom-StringData (Get-Content -LiteralPath (Join-Path $PackageDir "pdfer-features.txt") -Raw)
if ($features.mupdf -notin @("ON", "OFF") -or
    $features.ocr -notin @("TRUE", "FALSE") -or $features.qt_static -notin @("TRUE", "FALSE")) {
    throw "Invalid package feature metadata."
}
if ((Get-Content -LiteralPath (Join-Path $PackageDir "pdfer-version.txt") -Raw).Trim() -ne $ExpectedVersion) {
    throw "Package version does not match $ExpectedVersion."
}

# Verify every shipped file; reject missing, changed and unexpected members.
$listed = @{}
$fingerprint = (Get-Content -LiteralPath (Join-Path $PackageDir "pdfer-source-sha256.txt") -Raw).Trim()
if ($fingerprint -notmatch '^[0-9a-f]{64}$') { throw "Invalid source fingerprint." }
foreach ($line in (Get-Content -LiteralPath (Join-Path $PackageDir "SHA256SUMS.txt") -Encoding UTF8)) {
    if ($line -notmatch '^([0-9a-f]{64})  (.+)$') { throw "Invalid checksum line: $line" }
    $hash = $Matches[1]
    $name = $Matches[2]
    if ([IO.Path]::IsPathRooted($name) -or $name -match '(^|[/\\])\.\.([/\\]|$)' -or $listed.ContainsKey($name)) {
        throw "Invalid or duplicate package member: $name"
    }
    $listed[$name] = $true
    $path = Join-Path $PackageDir $name
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or
        (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() -ne $hash) {
        throw "Package checksum failed: $name"
    }
}
foreach ($file in (Get-ChildItem -LiteralPath $PackageDir -Recurse -File)) {
    $name = $file.FullName.Substring($PackageDir.Length + 1).Replace('\', '/')
    if ($name -ne "SHA256SUMS.txt" -and -not $listed.ContainsKey($name)) {
        throw "Unlisted package member: $name"
    }
}

function Invoke-PackageCommand([string]$Program, [string[]]$Arguments) {
    # Windows PowerShell 5 treats native stderr as ErrorRecords. Preserve the
    # diagnostics and judge native success by its exit code, including warnings.
    $ErrorActionPreference = "Continue"
    # Piping makes Windows PowerShell wait for a GUI-subsystem executable
    # (PDFer.exe); a bare call operator returns before it writes its output.
    $result = & $Program @Arguments 2>&1 | ForEach-Object { $_ }
    $code = $LASTEXITCODE
    if ($code -ne 0) { throw "Package command failed ($code): $Program`n$($result -join "`n")" }
    return ($result -join "`n").Trim()
}

$work = Join-Path ([IO.Path]::GetTempPath()) ("pdfer-check-" + [Guid]::NewGuid().ToString("N"))
$saved = @{}
foreach ($name in @("PDFER_TESSDATA", "TESSDATA_PREFIX", "QT_QPA_PLATFORM", "QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH", "PATH")) {
    $saved[$name] = [Environment]::GetEnvironmentVariable($name, "Process")
}
try {
    New-Item -ItemType Directory -Path $work | Out-Null
    [Environment]::SetEnvironmentVariable("PDFER_TESSDATA", $null, "Process")
    [Environment]::SetEnvironmentVariable("TESSDATA_PREFIX", $null, "Process")
    $env:QT_QPA_PLATFORM = "windows"
    [Environment]::SetEnvironmentVariable("QT_PLUGIN_PATH", $null, "Process")
    [Environment]::SetEnvironmentVariable("QT_QPA_PLATFORM_PLUGIN_PATH", $null, "Process")
    if ($env:OS -eq "Windows_NT") {
        # Do not let the developer's Qt/bin in PATH mask missing packaged DLLs.
        $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    }
    $reader = Join-Path $PackageDir "PDFer.exe"
    if ((Invoke-PackageCommand $reader @("--version")) -ne "PDFer $ExpectedVersion") {
        throw "Reader binary version differs from package metadata."
    }
    if ((Invoke-PackageCommand $reader @("--source-sha256")) -ne $fingerprint) {
        throw "Reader was not rebuilt from the configured source."
    }
    Invoke-PackageCommand $reader @("--smoke-test", (Join-Path $FixturesDir "sample.pdf")) | Write-Host
    if ($features.mupdf -eq "ON") {
        $cli = Join-Path $PackageDir "pdfer_pdf2md.exe"
        if ((Invoke-PackageCommand $cli @("--version")) -ne "pdfer_pdf2md $ExpectedVersion") {
            throw "Converter binary version differs from package metadata."
        }
        if ((Invoke-PackageCommand $cli @("--source-sha256")) -ne $fingerprint) {
            throw "Converter was not rebuilt from the configured source."
        }
        Invoke-PackageCommand $cli @((Join-Path $FixturesDir "sample.pdf"), "--out", (Join-Path $work "text.md")) | Write-Host
        if ((Get-Item -LiteralPath (Join-Path $work "text.md")).Length -eq 0) { throw "Empty text export." }
        if ($features.ocr -eq "TRUE") {
            $data = Join-Path $PackageDir "tessdata"
            $models = @{}
            foreach ($line in (Get-Content -LiteralPath (Join-Path $data "SHA256SUMS"))) {
                if ($line -notmatch '^([0-9a-f]{64})  (eng|chi_sim)\.traineddata$') { throw "Invalid model checksum." }
                $hash = $Matches[1]
                $language = $Matches[2]
                if ($models.ContainsKey($language)) { throw "Duplicate OCR model checksum." }
                $models[$language] = $true
                $model = Join-Path $data ($language + ".traineddata")
                if ((Get-FileHash -LiteralPath $model -Algorithm SHA256).Hash.ToLowerInvariant() -ne $hash) {
                    throw "OCR model checksum failed: $model"
                }
            }
            if ($models.Count -ne 2) { throw "OCR checksums must cover eng and chi_sim." }
            foreach ($language in @("eng", "chi_sim")) {
                if (-not (Test-Path -LiteralPath (Join-Path $data "$language.traineddata") -PathType Leaf)) {
                    throw "Missing OCR model: $language"
                }
            }
            # No --tessdata override: exercise discovery next to the shipped CLI.
            $md = Join-Path $work "scanned.md"
            Invoke-PackageCommand $cli @((Join-Path $FixturesDir "sample-scanned.pdf"), "--out", $md, "--ocr-lang", "chi_sim+eng") | Write-Host
            $recognized = [string](Get-Content -LiteralPath $md -Raw -Encoding UTF8)
            if ($recognized -notmatch '(?i)Hello scanned world 12345') {
                throw "Packaged OCR did not recognize the scanned fixture."
            }
        }
    } elseif ($features.ocr -eq "TRUE") {
        throw "OCR cannot be enabled without MuPDF."
    }
    Write-Host "[PASS] Windows package $ExpectedVersion"
} finally {
    foreach ($name in $saved.Keys) {
        [Environment]::SetEnvironmentVariable($name, $saved[$name], "Process")
    }
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
