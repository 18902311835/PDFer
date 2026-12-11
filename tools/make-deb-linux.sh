#!/bin/bash
# Configure, build and verify a Debian package. Extra arguments go to CMake.
set -euo pipefail

project_dir=$(cd "$(dirname "$0")/.." && pwd)
build_dir=${BUILD_DIR:-"$project_dir/build/linux-x64"}
out_dir=${OUT_DIR:-"$build_dir"}
mupdf_dir=${MUPDF_DIR:-$HOME/third_party/mupdf-1.27.2-source}
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN)}
cmake_bin=${CMAKE_BIN:-cmake}
ctest_bin=${CTEST_BIN:-ctest}
cpack_bin=${CPACK_BIN:-cpack}

mkdir -p "$build_dir" "$out_dir"
build_dir=$(cd "$build_dir" && pwd)
out_dir=$(cd "$out_dir" && pwd)
cmake_args=()
if [[ -n ${QT_PREFIX:-} ]]; then
    cmake_args+=("-DCMAKE_PREFIX_PATH=$QT_PREFIX")
fi
if [[ -n ${OPENSSL_ROOT_DIR:-} ]]; then
    cmake_args+=("-DOPENSSL_ROOT_DIR=$OPENSSL_ROOT_DIR")
fi
"$cmake_bin" -S "$project_dir" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DPDFER_BUILD_TESTS=ON -DPDFER_WITH_MUPDF=ON \
    -DPDFER_PACKAGE_DEB=ON "-DMUPDF_SOURCE_DIR=$mupdf_dir" \
    "${cmake_args[@]}" "$@"
"$cmake_bin" --build "$build_dir" --parallel "$jobs"
if [[ ${SKIP_TESTS:-0} != 1 ]]; then
    if [[ -z ${DISPLAY:-}${WAYLAND_DISPLAY:-} && -z ${QT_QPA_PLATFORM:-} ]]; then
        export QT_QPA_PLATFORM=offscreen
    fi
    (cd "$build_dir" && "$ctest_bin" --output-on-failure --no-tests=error)
fi

version=$(<"$build_dir/pdfer-version.txt")
scratch=$(mktemp -d "$out_dir/.pdfer-deb.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
(cd "$build_dir" && "$cpack_bin" -G DEB -B "$scratch")
packages=("$scratch"/pdfer_*.deb)
if [[ ${#packages[@]} != 1 || ! -f ${packages[0]} ]]; then
    echo "Expected exactly one PDFer Debian package" >&2
    exit 1
fi
package=${packages[0]}
deb_version=$(printf '%s' "$version" | sed 's/-rc/~rc/')
if [[ $(dpkg-deb -f "$package" Version) != "$deb_version" ]]; then
    echo "Debian package version differs from the build identifier" >&2
    exit 1
fi
depends=$(dpkg-deb -f "$package" Depends)
if ! grep -Eq '(^|, *)libc6([ :(,]|$)' <<< "$depends"; then
    echo "Debian dependency resolution failed. Check the installed Debian package database." >&2
    exit 1
fi
if [[ $depends != *'fonts-wqy-microhei | fonts-noto-cjk'* ]]; then
    echo "Debian package dependency missing: Chinese UI fonts" >&2
    exit 1
fi
if grep -qx 'qt_static=FALSE' "$build_dir/pdfer-features.txt"; then
    for library in libqt6core6 libqt6pdf6 libqt6pdfwidgets6 libqt6widgets6 qt6-qpa-plugins; do
        pattern=$library
        if [[ $library == libqt6core6 ]]; then
            pattern='libqt6core6(t64)?'
        fi
        if ! grep -Eq "(^|, *)${pattern}([ :(,]|$)" <<< "$depends"; then
            echo "Debian package dependency missing: $library" >&2
            exit 1
        fi
    done
fi
dpkg-deb -x "$package" "$scratch/extracted"
bash "$project_dir/tools/check-installed-linux.sh" "$scratch/extracted/usr" "$version"

name=$(basename "$package")
(cd "$scratch" && sha256sum "$name" > "$name.sha256")
mv -- "$scratch/$name" "$scratch/$name.sha256" "$out_dir/"
printf '%s\n' "$out_dir/$name"
