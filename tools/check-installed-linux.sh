#!/bin/bash
# Smoke-test an install or extracted package without starting the user's workspace.
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: check-installed-linux.sh <prefix> <expected-version>" >&2
    exit 2
fi
project_dir=$(cd "$(dirname "$0")/.." && pwd)
prefix=$(cd "$1" && pwd -P)
expected=$2
fixtures="$project_dir/tests/data"
reader="$prefix/bin/pdfer"
converter="$prefix/bin/pdfer_pdf2md"
share="$prefix/share/pdfer"
features="$share/pdfer-features.txt"

[[ $(<"$share/pdfer-version.txt") == "$expected" ]]
[[ $("$reader" --version) == "PDFer $expected" ]]
fingerprint=$(<"$share/pdfer-source-sha256.txt")
[[ $fingerprint =~ ^[0-9a-f]{64}$ ]]
[[ $("$reader" --source-sha256) == "$fingerprint" ]]
[[ -s $features && -s "$prefix/share/applications/pdfer.desktop" ]]
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
install -d -m 700 "$work/runtime"
export XDG_RUNTIME_DIR="$work/runtime"
export QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen}
"$reader" --smoke-test "$fixtures/sample.pdf"

if grep -qx 'mupdf=ON' "$features"; then
    for program in "$reader" "$converter"; do
        libraries=$(LC_ALL=C ldd "$program")
        if grep -q 'not found' <<< "$libraries"; then
            printf '%s\n' "$libraries" >&2
            exit 1
        fi
        library=$(sed -nE 's/^[[:blank:]]*libmupdf\.so[^[:blank:]]*[[:blank:]]*=>[[:blank:]]*(.*)[[:blank:]]+\(0x[[:xdigit:]]+\)$/\1/p' \
            <<< "$libraries")
        base="$prefix/lib/pdfer/"
        resolved=$(readlink -f -- "$library")
        if [[ -z $library || $resolved != "$base"* || ! -f $resolved ]]; then
            echo "Expected packaged MuPDF under $base, found: $library" >&2
            exit 1
        fi
    done
    [[ $("$converter" --version) == "pdfer_pdf2md $expected" ]]
    [[ $("$converter" --source-sha256) == "$fingerprint" ]]
    for script in pdf_roundtrip.py verify_fidelity.py; do
        test -s "$share/tools/$script"
    done
    "$converter" "$fixtures/sample.pdf" --out "$work/text.md"
    test -s "$work/text.md"
    if grep -qx 'ocr=TRUE' "$features"; then
        data="$share/tessdata"
        (cd "$data" && sha256sum --check --strict "$project_dir/resources/tessdata/SHA256SUMS")
        env -u PDFER_TESSDATA -u TESSDATA_PREFIX "$converter" "$fixtures/sample-scanned.pdf" \
            --out "$work/scanned.md" --ocr-lang chi_sim+eng
        grep -Fqi 'Hello scanned world 12345' "$work/scanned.md"
    fi
fi
printf 'Installation passed for %s\n' "$expected"
