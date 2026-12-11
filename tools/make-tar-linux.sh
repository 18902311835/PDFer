#!/bin/bash
# Package and verify an already compiled Linux build.
set -euo pipefail

project_dir=$(cd "$(dirname "$0")/.." && pwd)
build_dir=${BUILD_DIR:-"$project_dir/build/linux-x64"}
out_dir=${OUT_DIR:-"$build_dir"}
stage_root=${STAGE_DIR:-"$out_dir"}
cmake_bin=${CMAKE_BIN:-cmake}
version=$(<"$build_dir/pdfer-version.txt")
if [[ ! $version =~ ^[0-9]+\.[0-9]+\.[0-9]+(-rc[0-9]+)?$ ]]; then
    echo "Invalid build version: $version" >&2
    exit 1
fi
arch=$(sed -n 's/^arch=//p' "$build_dir/pdfer-features.txt")
case "$arch" in x86_64) suffix=x64 ;; arm64) suffix=arm64 ;; *) echo "Unsupported build architecture: $arch" >&2; exit 1 ;; esac
platform=${PDFER_PLATFORM:-linux}
case "$platform" in linux|kylin) ;; *) echo 'Unsupported package platform' >&2; exit 1 ;; esac
name="PDFer-$version-$platform-$suffix"
mkdir -p "$out_dir" "$stage_root"
out_dir=$(cd "$out_dir" && pwd)
scratch=$(mktemp -d "$(cd "$stage_root" && pwd)/.pdfer-portable.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
stage="$scratch/$name"

"$cmake_bin" -DPDFER_DIGEST_SOURCE_DIR="$project_dir" -DPDFER_DIGEST_OUTPUT="$scratch/current-source.txt" -P "$project_dir/cmake/pdfer-source-fingerprint.cmake"
cmp "$scratch/current-source.txt" "$build_dir/pdfer-source-sha256.txt"
"$cmake_bin" --install "$build_dir" --prefix "$stage"
install -m 0755 "$project_dir/resources/linux/pdfer-launcher.sh" "$stage/pdfer"
install -m 0755 "$project_dir/resources/linux/install-user.sh" "$stage/install-user.sh"
install -m 0644 "$project_dir/resources/linux/README-portable.txt" "$stage/README-portable.txt"
(
    cd "$stage"
    find . -type f ! -path './MANIFEST.sha256' -print0 | LC_ALL=C sort -z | xargs -0 sha256sum > MANIFEST.sha256
)
bash "$project_dir/tools/check-installed-linux.sh" "$stage" "$version"
(
    cd "$scratch"
    tar czf "$name.tar.gz" "$name"
    sha256sum "$name.tar.gz" > "$name.tar.gz.sha256"
)

# Capture the handoff from the actual archive and exercise the user installer.
mkdir "$scratch/extracted"
tar xzf "$scratch/$name.tar.gz" -C "$scratch/extracted"
user_prefix="$scratch/User Install"
PREFIX="$user_prefix" "$scratch/extracted/$name/install-user.sh"
bash "$project_dir/tools/check-installed-linux.sh" "$user_prefix" "$version"
mv -- "$scratch/$name.tar.gz" "$scratch/$name.tar.gz.sha256" "$out_dir/"
printf '%s\n' "$out_dir/$name.tar.gz"
