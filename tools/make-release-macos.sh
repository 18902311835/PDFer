#!/bin/bash
# Deploy, sign, smoke-test, then archive one macOS architecture.
set -euo pipefail
project_dir=$(cd "$(dirname "$0")/.." && pwd)
host_suffix=arm64; [[ $(uname -m) != x86_64 ]] || host_suffix=x64
build_dir=${BUILD_DIR:-"$project_dir/build/macos-$host_suffix"}
cmake_bin=${CMAKE_BIN:-cmake}
version=$(<"$build_dir/pdfer-version.txt")
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+(-rc[0-9]+)?$ ]] || { echo 'Invalid build version' >&2; exit 1; }
arch=$(sed -n 's/^arch=//p' "$build_dir/pdfer-features.txt")
case "$arch" in arm64) suffix=arm64 ;; x86_64) suffix=x64 ;; *) echo "Unsupported build architecture: $arch" >&2; exit 1 ;; esac
name="PDFer-$version-macos-$suffix"
dist=${OUT_DIR:-"$project_dir/dist"}
mkdir -p "$dist"
dist=$(cd "$dist" && pwd)
scratch=$(mktemp -d "$dist/.pdfer-macos.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
stage="$scratch/$name"
"$cmake_bin" -DPDFER_DIGEST_SOURCE_DIR="$project_dir" -DPDFER_DIGEST_OUTPUT="$scratch/current-source.txt" -P "$project_dir/cmake/pdfer-source-fingerprint.cmake"
cmp "$scratch/current-source.txt" "$build_dir/pdfer-source-sha256.txt"
"$cmake_bin" --install "$build_dir" --prefix "$stage"
if grep -qx 'qt_static=FALSE' "$stage/pdfer-features.txt"; then
    deploy=${MACDEPLOYQT:-macdeployqt}
    qt_prefix=${QT_PREFIX:-${QT_ROOT_DIR:-}}
    if [[ -n $qt_prefix ]]; then
        deploy="$qt_prefix/bin/macdeployqt"
        if [[ -f $qt_prefix/plugins/platforms/libqoffscreen.dylib ]]; then
            mkdir -p "$stage/PDFer.app/Contents/PlugIns/platforms"
            cp "$qt_prefix/plugins/platforms/libqoffscreen.dylib" "$stage/PDFer.app/Contents/PlugIns/platforms/"
        fi
    fi
    args=()
    [[ ! -f $stage/pdfer_pdf2md ]] || args+=("-executable=$stage/pdfer_pdf2md")
    "$deploy" "$stage/PDFer.app" -always-overwrite "${args[@]}"
fi
identity=${CODESIGN_IDENTITY:--}
if [[ $identity == - ]]; then
    codesign --force --deep --sign - "$stage/PDFer.app"
    [[ ! -f $stage/pdfer_pdf2md ]] || codesign --force --sign - "$stage/pdfer_pdf2md"
else
    codesign --force --deep --options runtime --timestamp --sign "$identity" "$stage/PDFer.app"
    [[ ! -f $stage/pdfer_pdf2md ]] || codesign --force --options runtime --timestamp --sign "$identity" "$stage/pdfer_pdf2md"
fi
{
    cat "$build_dir/pdfer-source-info.txt"
    printf 'Platform: macOS %s\n' "$arch"
    printf 'Signature identity: %s\n' "$identity"
    printf 'Build features and source fingerprint: pdfer-*.txt\n'
} > "$stage/SOURCE-INFO.txt"
(cd "$stage" && find . -type f ! -name SHA256SUMS -print0 | xargs -0 shasum -a 256 > SHA256SUMS)
(cd "$scratch" && ditto -c -k --sequesterRsrc --keepParent "$name" "$name.zip")
mkdir "$scratch/extracted"
ditto -x -k "$scratch/$name.zip" "$scratch/extracted"
bash "$project_dir/tools/check-installed-macos.sh" "$scratch/extracted/$name" "$version"
if [[ -n ${PDFER_NOTARY_PROFILE:-} ]]; then
    [[ $identity != - ]] || { echo 'Notarization requires a Developer ID signature' >&2; exit 1; }
    xcrun notarytool submit "$scratch/$name.zip" --keychain-profile "$PDFER_NOTARY_PROFILE" --wait
    # Notarization is recorded for this ZIP; distribute this exact submitted file.
fi
(cd "$scratch" && shasum -a 256 "$name.zip" > "$name.zip.sha256")
mv -f "$scratch/$name.zip" "$scratch/$name.zip.sha256" "$dist/"
printf 'PDFer macOS archive: %s/%s.zip\n' "$dist" "$name"
