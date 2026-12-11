#!/bin/bash
# Native Mac mini builds: Apple Silicon arm64 or Intel x86_64.
set -euo pipefail
project_dir=$(cd "$(dirname "$0")/.." && pwd)
arch=${PDFER_ARCH:-$(uname -m)}
case "$arch" in arm64|aarch64) arch=arm64; suffix=arm64 ;; x86_64|amd64) arch=x86_64; suffix=x64 ;; *) echo "Unsupported target: $arch" >&2; exit 1 ;; esac
build_dir=${BUILD_DIR:-"$project_dir/build/macos-$suffix"}
cmake_bin=${CMAKE_BIN:-cmake}
ctest_bin=${CTEST_BIN:-ctest}
mupdf_dir=${MUPDF_DIR:-"$HOME/third_party/mupdf-1.27.2-source"}
args=()
[[ -z ${QT_PREFIX:-} ]] || args+=("-DCMAKE_PREFIX_PATH=$QT_PREFIX")
[[ -z ${RELEASE_VERSION:-} ]] || args+=("-DPDFER_RELEASE_VERSION=$RELEASE_VERSION")
"$cmake_bin" -S "$project_dir" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DPDFER_BUILD_TESTS=ON "-DPDFER_EXPECT_ARCH=$arch" \
    "-DCMAKE_OSX_ARCHITECTURES=$arch" "-DCMAKE_OSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-13.0}" \
    "-DPDFER_WITH_MUPDF=${PDFER_WITH_MUPDF:-ON}" "-DPDFER_ENABLE_OCR=${PDFER_ENABLE_OCR:-ON}" \
    "-DMUPDF_SOURCE_DIR=$mupdf_dir" "${args[@]}" "$@"
"$cmake_bin" --build "$build_dir" --parallel "${JOBS:-$(sysctl -n hw.ncpu)}"
QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen} "$ctest_bin" --test-dir "$build_dir" --output-on-failure --no-tests=error
printf 'PDFer.app: %s/PDFer.app\n' "$build_dir"
