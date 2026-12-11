#!/bin/bash
# ============================================================
# 在 Linux（含麒麟 aarch64）上构建 PDFer 需要的 OCR 版 MuPDF 共享库。
#
# 与 build-mupdf-linux.sh 的区别：
#   - 输出到 build/shared-ocr-release，不覆盖阅读器用的 build/release；
#   - 启用 tesseract=yes，使用 MuPDF 自带的 Tesseract 5.x / Leptonica；
#   - 不再关闭 FZ_ENABLE_OCR_OUTPUT。
#
# 用法：
#   tools/build-mupdf-ocr-linux.sh /path/to/mupdf-1.27.2-source
#
# 产物：
#   <mupdf>/build/shared-ocr-release/libmupdf.so
# ============================================================
set -e

MUPDF_SRC="${1:-${MUPDF_DIR:-}}"
if [ -z "$MUPDF_SRC" ] || [ ! -f "$MUPDF_SRC/Makefile" ]; then
    echo "用法: $0 <mupdf-1.27.2-source>" >&2
    exit 1
fi

PROJECT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SYMS="$PROJECT_DIR/cmake/lcms2-symbols.txt"
PREFIX_DIR="${MUPDF_SRC}/build/lcms-prefix"
mkdir -p "$PREFIX_DIR"

# lcms2 自身：全部符号加前缀（含 sscanf，避免覆盖 libc 的 sscanf）。
tr -d '\r' < "$SYMS" | awk 'BEGIN{print "#pragma once"} {print "#define " $0 " mpdf_" $0}' \
    > "$PREFIX_DIR/lcms_prefix.h"

# MuPDF 核心：保留 libc 的 sscanf。
tr -d '\r' < "$SYMS" | grep -vx sscanf \
    | awk 'BEGIN{print "#pragma once"} {print "#define " $0 " mpdf_" $0}' \
    > "$PREFIX_DIR/lcms_prefix_core.h"

cd "$MUPDF_SRC"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
make -j"$JOBS" shared=yes build=release OUT=build/shared-ocr-release \
    HAVE_X11=no HAVE_GLUT=no HAVE_CURL=no USE_SYSTEM_CURL=no \
    mujs=no html=no xps=no svg=no extract=no archive=no barcode=no \
    tofu=yes tofu_cjk_ext=yes \
    tesseract=yes USE_SYSTEM_TESSERACT=no USE_SYSTEM_LEPTONICA=no \
    XCXXFLAGS="-std=c++17" \
    XLIB_LDFLAGS="-Wl,-Bsymbolic" \
    XCFLAGS="-include $PREFIX_DIR/lcms_prefix_core.h -DHAVE_LCMS2MT=1 -DFZ_ENABLE_CBZ=0 -DFZ_ENABLE_IMG=0 -DFZ_ENABLE_FB2=0 -DFZ_ENABLE_MOBI=0 -DFZ_ENABLE_TXT=0 -DFZ_ENABLE_OFFICE=0" \
    LCMS2_BUILD_CFLAGS="-include $PREFIX_DIR/lcms_prefix.h" \
    libs

ls -l build/shared-ocr-release/libmupdf.so
