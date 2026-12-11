#!/bin/bash
# Native Linux x64 / Kylin x64 or arm64 build; Qt can come from the system.
set -euo pipefail
project_dir=$(cd "$(dirname "$0")/.." && pwd)
arch=$(uname -m)
case "$arch" in x86_64|amd64) arch=x86_64 ;; aarch64|arm64) arch=arm64 ;; *) echo "Unsupported target: $arch" >&2; exit 1 ;; esac
platform=${PDFER_PLATFORM:-linux}
case "$platform" in linux|kylin) ;; *) echo 'PDFER_PLATFORM must be linux or kylin' >&2; exit 1 ;; esac
suffix=x64; [[ $arch != arm64 ]] || suffix=arm64
build_dir=${BUILD_DIR:-"$project_dir/build/$platform-$suffix"}
cmake_bin=${CMAKE_BIN:-cmake}
ctest_bin=${CTEST_BIN:-ctest}
mupdf_dir=${MUPDF_DIR:-"$HOME/third_party/mupdf-1.27.2-source"}
args=()
[[ -z ${QT_PREFIX:-} ]] || args+=("-DCMAKE_PREFIX_PATH=$QT_PREFIX")
[[ -z ${OPENSSL_ROOT_DIR:-} ]] || args+=("-DOPENSSL_ROOT_DIR=$OPENSSL_ROOT_DIR")
[[ -z ${RELEASE_VERSION:-} ]] || args+=("-DPDFER_RELEASE_VERSION=$RELEASE_VERSION")
"$cmake_bin" -S "$project_dir" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DPDFER_BUILD_TESTS=ON "-DPDFER_EXPECT_ARCH=$arch" \
    "-DPDFER_WITH_MUPDF=${PDFER_WITH_MUPDF:-ON}" \
    "-DPDFER_ENABLE_OCR=${PDFER_ENABLE_OCR:-ON}" \
    "-DMUPDF_SOURCE_DIR=$mupdf_dir" "${args[@]}" "$@"
"$cmake_bin" --build "$build_dir" --parallel "${JOBS:-$(getconf _NPROCESSORS_ONLN)}"
if [[ -z ${DISPLAY:-}${WAYLAND_DISPLAY:-}${QT_QPA_PLATFORM:-} ]]; then export QT_QPA_PLATFORM=offscreen; fi
"$ctest_bin" --test-dir "$build_dir" --output-on-failure --no-tests=error
