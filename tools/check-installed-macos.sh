#!/bin/bash
# Validate an installed app + CLI and discover OCR data from their shipped paths.
set -euo pipefail
[[ $# == 2 ]] || { echo "Usage: $0 <package> <expected-version>" >&2; exit 2; }
project_dir=$(cd "$(dirname "$0")/.." && pwd)
prefix=$(cd "$1" && pwd -P)
expected=$2
reader="$prefix/PDFer.app/Contents/MacOS/PDFer"
converter="$prefix/pdfer_pdf2md"
features="$prefix/pdfer-features.txt"
[[ $(<"$prefix/pdfer-version.txt") == "$expected" ]]
fingerprint=$(<"$prefix/pdfer-source-sha256.txt")
[[ $fingerprint =~ ^[0-9a-f]{64}$ ]]
[[ $("$reader" --version) == "PDFer $expected" ]]
[[ $("$reader" --source-sha256) == "$fingerprint" ]] || { echo "Reader source fingerprint mismatch" >&2; exit 1; }
codesign --verify --deep --strict "$prefix/PDFer.app"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
unset PDFER_TESSDATA TESSDATA_PREFIX QT_PLUGIN_PATH QT_QPA_PLATFORM_PLUGIN_PATH DYLD_LIBRARY_PATH DYLD_FRAMEWORK_PATH
if [[ -z ${QT_QPA_PLATFORM:-} ]]; then
    if grep -qx 'qt_static=TRUE' "$features" || [[ -f $prefix/PDFer.app/Contents/PlugIns/platforms/libqoffscreen.dylib ]]; then
        export QT_QPA_PLATFORM=offscreen
    else
        export QT_QPA_PLATFORM=cocoa
    fi
fi
"$reader" --smoke-test "$project_dir/tests/data/sample.pdf"
if grep -qx 'mupdf=ON' "$features"; then
    codesign --verify --strict "$converter"
    [[ $("$converter" --version) == "pdfer_pdf2md $expected" ]]
    [[ $("$converter" --source-sha256) == "$fingerprint" ]]
    # Installed binaries must not retain an absolute Qt/MuPDF development path.
    for program in "$reader" "$converter"; do
        if otool -L "$program" | tail -n +2 | grep -E '^[[:space:]]+/' | grep -Ev '^[[:space:]]+(/usr/lib/|/System/Library/)'; then
            echo "Found a non-system absolute dependency in $program" >&2; exit 1
        fi
    done
    "$converter" "$project_dir/tests/data/sample.pdf" --out "$work/text.md"
    test -s "$work/text.md"
    if grep -qx 'ocr=TRUE' "$features"; then
        data="$prefix/PDFer.app/Contents/Resources/tessdata"
        (cd "$data" && shasum -a 256 -c "$project_dir/resources/tessdata/SHA256SUMS")
        "$converter" "$project_dir/tests/data/sample-scanned.pdf" --out "$work/scanned.md" --ocr-lang chi_sim+eng
        grep -Fqi 'Hello scanned world 12345' "$work/scanned.md" || { echo 'Packaged OCR did not recognize the scanned fixture' >&2; exit 1; }
    fi
fi
if [[ -f $prefix/SHA256SUMS ]]; then
    (cd "$prefix" && shasum -a 256 -c SHA256SUMS >/dev/null)
fi
printf 'PDFer macOS package passed: %s\n' "$expected"
