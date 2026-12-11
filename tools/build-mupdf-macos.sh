#!/bin/bash
# Build the matching shared MuPDF engine with bundled Tesseract/Leptonica.
set -euo pipefail
mupdf_src=${1:-${MUPDF_DIR:-}}
if [[ -z $mupdf_src || ! -f $mupdf_src/Makefile ]]; then echo "Usage: $0 <mupdf-1.27.2-source>" >&2; exit 1; fi
project_dir=$(cd "$(dirname "$0")/.." && pwd)
mupdf_src=$(cd "$mupdf_src" && pwd)
prefix_dir="$mupdf_src/build/pdfer-lcms-prefix"
mkdir -p "$prefix_dir"
tr -d '\r' < "$project_dir/cmake/lcms2-symbols.txt" | grep -vx sscanf |
    awk 'BEGIN{print "#pragma once"} {print "#define " $0 " mpdf_" $0}' > "$prefix_dir/lcms_prefix_core.h"
arch=${PDFER_ARCH:-$(uname -m)}
case "$arch" in arm64|x86_64) ;; *) echo "Unsupported target: $arch" >&2; exit 1 ;; esac
ocr=${PDFER_ENABLE_OCR:-ON}
case "$ocr" in ON) output=build/shared-ocr-release-$arch; ocr_args=(tesseract=yes USE_SYSTEM_TESSERACT=no USE_SYSTEM_LEPTONICA=no); extra_flags= ;; OFF) output=build/shared-release-$arch; ocr_args=(tesseract=no); extra_flags=-DFZ_ENABLE_OCR_OUTPUT=0 ;; *) echo 'PDFER_ENABLE_OCR must be ON or OFF' >&2; exit 1 ;; esac
minimum=${MACOSX_DEPLOYMENT_TARGET:-13.0}
cd "$mupdf_src"
make -j"${JOBS:-$(sysctl -n hw.ncpu)}" shared=yes build=release "OUT=$output" \
    HAVE_X11=no HAVE_GLUT=no HAVE_CURL=no USE_SYSTEM_CURL=no \
    mujs=no html=no xps=no svg=no extract=no archive=no barcode=no tofu=yes tofu_cjk_ext=yes \
    "${ocr_args[@]}" \
    "XCXXFLAGS=-std=c++17 -arch $arch -mmacosx-version-min=$minimum" \
    "XLIB_LDFLAGS=-arch $arch -mmacosx-version-min=$minimum" \
    "XCFLAGS=-arch $arch -mmacosx-version-min=$minimum -include \"$prefix_dir/lcms_prefix_core.h\" -DHAVE_LCMS2MT=1 -DFZ_ENABLE_CBZ=0 -DFZ_ENABLE_IMG=0 -DFZ_ENABLE_FB2=0 -DFZ_ENABLE_MOBI=0 -DFZ_ENABLE_TXT=0 -DFZ_ENABLE_OFFICE=0 $extra_flags" \
    "LCMS2_BUILD_CFLAGS=-arch $arch -mmacosx-version-min=$minimum -include \"$prefix_dir/lcms_prefix_core.h\"" libs
library="$output/libmupdf.dylib"
install_name_tool -id @rpath/libmupdf.dylib "$library"
codesign --force --sign - "$library"
printf 'MuPDF OCR=%s %s: %s/%s\n' "$ocr" "$arch" "$mupdf_src" "$library"
