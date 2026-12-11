# ============================================================
# MuPDF 1.27.2 静态库集成（仅 Windows + MSVC）。
#
# 只启用 PDF 文档代理：
#   - 关闭 HTML / XPS / SVG / CBZ / Reflow、JavaScript、DOCX/ODT 输出
#     与条码，避免引入 harfbuzz / mujs / libarchive / zxing 等额外库；
#   - PDFER_ENABLE_OCR=ON 时额外编入 MuPDF 自带的 Tesseract 5 与
#     Leptonica（libtesseract.vcxproj / libleptonica.vcxproj），并给
#     mupdf_core 定义 HAVE_TESSERACT / HAVE_LEPTONICA 打开 OCR 设备；
#   - 嵌入 Base14 与 DroidSansFallback 字体，供未嵌入字体的 PDF 和中日韩批注使用。
#
# 源文件清单直接取自 MuPDF 自带的 MSVC 工程（platform/win32/*.vcxproj），
# 升级 MuPDF 版本时不需要手工维护。
# ============================================================

set(MUPDF_SOURCE_DIR "E:/third_party/mupdf-1.27.2-source"
    CACHE PATH "MuPDF source tree (1.27.x)")

if(NOT EXISTS "${MUPDF_SOURCE_DIR}/include/mupdf/fitz/version.h")
    message(FATAL_ERROR "Missing MuPDF version header under MUPDF_SOURCE_DIR")
endif()
file(STRINGS "${MUPDF_SOURCE_DIR}/include/mupdf/fitz/version.h" _pdfer_engine_version
    REGEX "^#define FZ_VERSION ")
if(NOT _pdfer_engine_version MATCHES "\"1\\.27\\.2\"")
    message(FATAL_ERROR "PDFer requires matching MuPDF 1.27.2 headers and libraries")
endif()

# 从 vcxproj 中提取 ClCompile 清单。ExcludedFromBuild 的条目
# （MSVC 工程里 mujs 被排除）会被跳过。
function(pdfer_mupdf_collect_sources vcxproj out_var)
    if(NOT EXISTS "${vcxproj}")
        message(FATAL_ERROR "MuPDF project file not found: ${vcxproj}")
    endif()

    file(READ "${vcxproj}" _xml)

    string(REGEX REPLACE
        "<ClCompile Include=\"[^\"]+\"[ \t\r\n]*>[ \t\r\n]*<ExcludedFromBuild>true</ExcludedFromBuild>[ \t\r\n]*</ClCompile>"
        "" _xml "${_xml}")

    string(REGEX MATCHALL "<ClCompile Include=\"[^\"]+\"" _items "${_xml}")

    get_filename_component(_base "${vcxproj}" DIRECTORY)

    set(_files "")
    foreach(_item IN LISTS _items)
        string(REGEX REPLACE "^<ClCompile Include=\"([^\"]+)\"" "\\1" _rel "${_item}")
        string(REPLACE "\\" "/" _rel "${_rel}")
        get_filename_component(_abs "${_base}/${_rel}" ABSOLUTE)
        list(APPEND _files "${_abs}")
    endforeach()

    set(${out_var} "${_files}" PARENT_SCOPE)
endfunction()

# ---- Unix: one shared-engine integration for Linux, Kylin and macOS ----
if(UNIX)
    if(APPLE)
        set(_pdfer_mupdf_filename "libmupdf.dylib")
        set(_pdfer_mupdf_arch_suffix "-${PDFER_TARGET_ARCH}")
    else()
        set(_pdfer_mupdf_filename "libmupdf.so")
        set(_pdfer_mupdf_arch_suffix "")
    endif()
    set(PDFER_MUPDF_BUILD_DIR "${MUPDF_SOURCE_DIR}/build/shared-release${_pdfer_mupdf_arch_suffix}"
        CACHE PATH "Directory containing the shared MuPDF library")
    set(PDFER_MUPDF_OCR_BUILD_DIR "${MUPDF_SOURCE_DIR}/build/shared-ocr-release${_pdfer_mupdf_arch_suffix}"
        CACHE PATH "Directory containing the OCR-enabled shared MuPDF library")

    function(pdfer_add_mupdf)
        set(_lib_dir "${PDFER_MUPDF_BUILD_DIR}")
        if(PDFER_ENABLE_OCR)
            set(_lib_dir "${PDFER_MUPDF_OCR_BUILD_DIR}")
        endif()
        set(_lib "${_lib_dir}/${_pdfer_mupdf_filename}")
        if(NOT EXISTS "${_lib}" OR NOT EXISTS "${MUPDF_SOURCE_DIR}/include/mupdf/fitz.h")
            message(FATAL_ERROR
                "Missing matching MuPDF headers/shared library: ${_lib}. "
                "Build it with the platform MuPDF script; set MUPDF_SOURCE_DIR and "
                "PDFER_MUPDF_OCR_BUILD_DIR (OCR) or PDFER_MUPDF_BUILD_DIR (non-OCR).")
        endif()
        add_library(pdfer_mupdf_external SHARED IMPORTED GLOBAL)
        set_target_properties(pdfer_mupdf_external PROPERTIES
            IMPORTED_LOCATION "${_lib}"
            INTERFACE_INCLUDE_DIRECTORIES "${MUPDF_SOURCE_DIR}/include")
        set(PDFER_MUPDF_BUILD_DIR "${_lib_dir}" PARENT_SCOPE)
    endfunction()

    function(pdfer_link_mupdf target)
        target_link_libraries(${target} PRIVATE pdfer_mupdf_external)
        if(NOT APPLE)
            target_link_libraries(${target} PRIVATE m pthread dl)
        endif()
    endfunction()

    function(pdfer_mupdf_check_ocr out_var)
        # MuPDF 1.27.2 retains OCR device stubs when OCR is disabled; the stub
        # error text distinguishes it. Packaged OCR must also pass a real scan.
        get_target_property(_lib pdfer_mupdf_external IMPORTED_LOCATION)
        find_program(_pdfer_grep NAMES grep REQUIRED)
        execute_process(COMMAND "${_pdfer_grep}" -a -q "OCR Disabled in this build" "${_lib}"
            RESULT_VARIABLE _result ERROR_QUIET)
        set(_has_ocr FALSE)
        if(_result EQUAL 1)
            set(_has_ocr TRUE)
        endif()
        set(${out_var} ${_has_ocr} PARENT_SCOPE)
    endfunction()
    return()
endif()

if(NOT (WIN32 AND MSVC))
    set(PDFER_MUPDF_LIBRARY "" CACHE FILEPATH "Path to a prebuilt MuPDF 1.27.2 shared library")

    function(pdfer_add_mupdf)
        if(NOT EXISTS "${PDFER_MUPDF_LIBRARY}" OR
           NOT EXISTS "${MUPDF_SOURCE_DIR}/include/mupdf/fitz.h")
            message(FATAL_ERROR
                "Set PDFER_MUPDF_LIBRARY and MUPDF_SOURCE_DIR to matching MuPDF 1.27.2 binaries and headers, or disable PDFER_WITH_MUPDF.")
        endif()
        add_library(pdfer_mupdf_external SHARED IMPORTED GLOBAL)
        set_target_properties(pdfer_mupdf_external PROPERTIES
            IMPORTED_LOCATION "${PDFER_MUPDF_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${MUPDF_SOURCE_DIR}/include")
    endfunction()

    function(pdfer_link_mupdf target)
        target_link_libraries(${target} PRIVATE pdfer_mupdf_external)
    endfunction()
    return()
endif()

function(pdfer_add_mupdf)

    set(_win32 "${MUPDF_SOURCE_DIR}/platform/win32")

    pdfer_mupdf_collect_sources(
        "${_win32}/libthirdparty.vcxproj" _thirdparty)
    pdfer_mupdf_collect_sources(
        "${_win32}/libmupdf.vcxproj" _mupdf)

    # 只保留 PDF 需要的部分。
    list(FILTER _mupdf EXCLUDE REGEX "/source/(html|xps|svg|cbz|reflow)/")
    list(FILTER _thirdparty EXCLUDE REGEX "/thirdparty/mujs/")
    list(FILTER _thirdparty EXCLUDE REGEX "/thirdparty/gumbo-parser/")
    # lcms2 单独编成 mupdf_lcms（符号加前缀），见下面的「lcms2 符号隔离」。
    list(FILTER _thirdparty EXCLUDE REGEX "/thirdparty/lcms2/")
    # libjpeg 单独编成 mupdf_jpeg（符号加前缀），见下面的「libjpeg 符号隔离」。
    set(_jpeg_sources ${_thirdparty})
    list(FILTER _jpeg_sources INCLUDE REGEX "/thirdparty/libjpeg/")
    list(FILTER _thirdparty EXCLUDE REGEX "/thirdparty/libjpeg/")

    if(NOT _mupdf OR NOT _thirdparty)
        message(FATAL_ERROR "Failed to parse MuPDF source lists")
    endif()

    set(_tp "${MUPDF_SOURCE_DIR}/thirdparty")
    set(_scripts "${MUPDF_SOURCE_DIR}/scripts")

    set(_common_includes
        "${MUPDF_SOURCE_DIR}/include"
        "${_scripts}/freetype"
        "${_scripts}/libjpeg"
        "${_tp}/brotli/c/include"
        "${_tp}/jbig2dec"
        "${_tp}/libjpeg"
        "${_tp}/openjpeg/src/lib/openjp2"
        "${_tp}/zlib"
        "${_tp}/freetype/include"
        "${_tp}/freetype/include/freetype"
        "${_tp}/lcms2/include")

    # 关闭不需要的文档代理和功能；PDF 保持默认启用。
    set(_feature_defines
        WIN64
        OPJ_STATIC
        HAVE_LCMS2MT=1
        FZ_ENABLE_JS=0
        FZ_ENABLE_XPS=0
        FZ_ENABLE_SVG=0
        FZ_ENABLE_CBZ=0
        FZ_ENABLE_IMG=0
        FZ_ENABLE_HTML=0
        FZ_ENABLE_EPUB=0
        FZ_ENABLE_FB2=0
        FZ_ENABLE_MOBI=0
        FZ_ENABLE_TXT=0
        FZ_ENABLE_OFFICE=0
        FZ_ENABLE_BARCODE=0
        FZ_ENABLE_OCR_OUTPUT=0
        FZ_ENABLE_DOCX_OUTPUT=0
        FZ_ENABLE_ODT_OUTPUT=0
        TOFU
        TOFU_CJK_EXT)

    # config.h 只有在同时定义 HAVE_LEPTONICA 和 HAVE_TESSERACT 时才不定义
    # OCR_DISABLED，ocr-device.c 也才会编出真正的实现。
    if(PDFER_ENABLE_OCR)
        list(APPEND _feature_defines HAVE_TESSERACT HAVE_LEPTONICA)
    endif()

    add_library(mupdf_thirdparty STATIC ${_thirdparty})
    target_include_directories(mupdf_thirdparty PRIVATE ${_common_includes})
    target_compile_definitions(mupdf_thirdparty PRIVATE
        FT2_BUILD_LIBRARY
        USE_JPIP=1
        "FT_CONFIG_MODULES_H=\"slimftmodules.h\""
        "FT_CONFIG_OPTIONS_H=\"slimftoptions.h\""
        verbose=-1)
    target_compile_options(mupdf_thirdparty PRIVATE /W0 /bigobj)

    # ---- lcms2 符号隔离 ----
    # Qt6Pdf 里静态链接了 PDFium，而 PDFium 自带一份 lcms2，与 MuPDF 的
    # thirdparty/lcms2 重名。链接器会把 MuPDF 对 cms* 的调用绑到 PDFium
    # 那一份上，两者实现并不兼容，结果就是 GUI 进程里 fz_new_context()
    # 直接崩溃（纯转换器测试不链接 Qt6Pdf，所以测不出来）。
    #
    # 解决办法：把 MuPDF 这一份 lcms2 拿出来单独编译，用前缀头（/FI）把
    # 它所有的全局符号改名为 mpdf_<原名>；mupdf_core 里的调用点用同一个
    # 头文件，因此也一起改名。符号清单见 cmake/lcms2-symbols.txt
    # （由 dumpbin /symbols 列出 mupdf_lcms.lib 的全局符号得到；升级 MuPDF
    # 后按同样方法重列，漏掉的符号会在链接时报 LNK2005 重定义）。
    set(_lcms_prefix_header
        "${CMAKE_CURRENT_BINARY_DIR}/pdfer-lcms/lcms_prefix.h")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/lcms2-symbols.txt"
        _lcms_symbols)
    set(_lcms_prefix_content
        "/* 由 cmake/mupdf.cmake 生成：给 MuPDF 自带的 lcms2 符号加前缀。 */\n#pragma once\n")
    foreach(_symbol IN LISTS _lcms_symbols)
        string(APPEND _lcms_prefix_content
            "#define ${_symbol} mpdf_${_symbol}\n")
    endforeach()
    file(GENERATE OUTPUT "${_lcms_prefix_header}" CONTENT "${_lcms_prefix_content}")

    file(GLOB _lcms_sources "${_tp}/lcms2/src/*.c")
    add_library(mupdf_lcms STATIC ${_lcms_sources})
    target_include_directories(mupdf_lcms PRIVATE ${_common_includes})
    target_compile_options(mupdf_lcms PRIVATE /W0
        "/FI${_lcms_prefix_header}")

    # ---- libjpeg 符号隔离 ----
    # Qt 静态包里的 PDFium 自带一份 libjpeg-turbo（v8 ABI，JPEG_LIB_VERSION 80），
    # MuPDF 的 thirdparty/libjpeg 是 IJG libjpeg 9.6（v9 ABI）。两者符号同名，
    # 而 mupdf_thirdparty 在链接命令里排在 Qt6BundledLibjpeg 之前，PDFium 的
    # jpeg_* 调用会绑到 v9 实现上；struct 布局/版本校验不匹配，表现为含 JPEG
    # 图片的 PDF（扫描件）整页空白。
    #
    # 解决办法与 lcms2 相同：把 MuPDF 这份 libjpeg 单独编译，用前缀头（/FI）
    # 把符号改名为 mpdf_<原名>；mupdf_core 用同一个头，调用点也一起改名。
    # 这样 PDFium 只能绑到 Qt6BundledLibjpeg（v8），MuPDF 仍用自带的 9.6。
    # 符号清单见 cmake/libjpeg-symbols.txt（dumpbin /symbols 列出 libjpeg
    # 目标文件的全局符号得到；升级 MuPDF 后按同样方法重列，漏掉的符号会在
    # 链接时报 mpdf_jpeg_* 未解析）。
    set(_jpeg_prefix_header
        "${CMAKE_CURRENT_BINARY_DIR}/pdfer-jpeg/jpeg_prefix.h")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/libjpeg-symbols.txt"
        _jpeg_symbols)
    set(_jpeg_prefix_content
        "/* 由 cmake/mupdf.cmake 生成：给 MuPDF 自带的 libjpeg 符号加前缀。 */\n#pragma once\n")
    foreach(_symbol IN LISTS _jpeg_symbols)
        string(APPEND _jpeg_prefix_content
            "#define ${_symbol} mpdf_${_symbol}\n")
    endforeach()
    file(GENERATE OUTPUT "${_jpeg_prefix_header}" CONTENT "${_jpeg_prefix_content}")

    add_library(mupdf_jpeg STATIC ${_jpeg_sources})
    target_include_directories(mupdf_jpeg PRIVATE ${_common_includes})
    target_compile_options(mupdf_jpeg PRIVATE /W0
        "/FI${_jpeg_prefix_header}")

    add_library(mupdf_core STATIC ${_mupdf})
    target_include_directories(mupdf_core PRIVATE ${_common_includes})
    target_compile_definitions(mupdf_core PRIVATE ${_feature_defines})
    target_compile_options(mupdf_core PRIVATE /W0 /bigobj
        "/FI${_lcms_prefix_header}"
        "/FI${_jpeg_prefix_header}")
    add_dependencies(mupdf_core mupdf_thirdparty)

    # ---- OCR：MuPDF 内置的 Tesseract 5 + Leptonica ----
    # 源文件清单同样取自 vcxproj。Leptonica 的可选编解码器全部走 stub
    # （HAVE_LIB*=0），因此不链接任何真实的 jpeg/png/zlib，不会与 MuPDF
    # 自己的 thirdparty 副本重定义。
    if(PDFER_ENABLE_OCR)
        pdfer_mupdf_collect_sources(
            "${_win32}/libleptonica.vcxproj" _leptonica_sources)
        pdfer_mupdf_collect_sources(
            "${_win32}/libtesseract.vcxproj" _tesseract_sources)
        if(NOT _leptonica_sources OR NOT _tesseract_sources)
            message(FATAL_ERROR "Failed to parse MuPDF OCR source lists")
        endif()

        set(_lept_src "${_tp}/leptonica/src")
        set(_tess "${_tp}/tesseract")

        # source/fitz/leptonica-wrap.c + thirdparty/leptonica/src/*.c。
        add_library(mupdf_leptonica STATIC ${_leptonica_sources})
        target_include_directories(mupdf_leptonica PRIVATE
            "${MUPDF_SOURCE_DIR}/include"
            "${_lept_src}"
            "${_scripts}/tesseract")
        target_compile_definitions(mupdf_leptonica PRIVATE
            HAVE_LEPTONICA
            LEPTONICA_INTERCEPT_ALLOC=1
            HAVE_LIBPNG=0
            HAVE_LIBTIFF=0
            HAVE_LIBJPEG=0
            HAVE_LIBZ=0
            HAVE_LIBGIF=0
            HAVE_LIBUNGIF=0
            HAVE_LIBWEBP=0
            HAVE_LIBWEBP_ANIM=0
            HAVE_LIBJP2K=0
            _CRT_SECURE_NO_WARNINGS
            WIN32)
        target_compile_options(mupdf_leptonica PRIVATE /W0)

        # source/fitz/tessocr.cpp + thirdparty/tesseract/src/**/*.cpp。
        # scripts/tesseract 提供生成版 version.h / endianness.h。
        add_library(mupdf_tesseract STATIC ${_tesseract_sources})
        target_include_directories(mupdf_tesseract PRIVATE
            "${MUPDF_SOURCE_DIR}/include"
            "${_lept_src}"
            "${_tess}/include"
            "${_tess}/src/api"
            "${_tess}/src/arch"
            "${_tess}/src/ccmain"
            "${_tess}/src/ccstruct"
            "${_tess}/src/ccutil"
            "${_tess}/src/classify"
            "${_tess}/src/dict"
            "${_tess}/src/lstm"
            "${_tess}/src/textord"
            "${_tess}/src/viewer"
            "${_tess}/src/wordrec"
            "${_tess}/src/cutil"
            "${_scripts}/tesseract")
        target_compile_definitions(mupdf_tesseract PRIVATE
            HAVE_LEPTONICA
            HAVE_TESSERACT
            TESSERACT_IMAGEDATA_AS_PIX
            TESSERACT_DISABLE_DEBUG_FONTS
            GRAPHICS_DISABLED
            DISABLED_LEGACY_ENGINE
            _CRT_SECURE_NO_WARNINGS
            WIN32)
        target_compile_options(mupdf_tesseract PRIVATE /W0 /bigobj)
        set_target_properties(mupdf_tesseract PROPERTIES
            CXX_STANDARD 17
            CXX_STANDARD_REQUIRED ON)
        target_link_libraries(mupdf_tesseract PRIVATE mupdf_leptonica)
        add_dependencies(mupdf_tesseract mupdf_leptonica)

        message(STATUS ">>> PDFer: OCR enabled (Tesseract 5 + Leptonica, static)")
    endif()

    # ---- 内嵌字体资源 ----
    # bin2coff 把二进制文件转成 COFF .obj，导出
    # _binary_<name> / _binary_<name>_size 两个符号，
    # 这正是 source/fitz/noto.c 在非 objcopy 构建下引用的命名。
    add_executable(mupdf_bin2coff "${_scripts}/bin2coff.c")
    target_compile_options(mupdf_bin2coff PRIVATE /W0)
    set_target_properties(mupdf_bin2coff PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mupdf-tools")

    file(GLOB _base14_fonts
        "${MUPDF_SOURCE_DIR}/resources/fonts/urw/*.cff")
    if(NOT _base14_fonts)
        message(FATAL_ERROR "Base14 fonts not found under ${MUPDF_SOURCE_DIR}/resources/fonts/urw")
    endif()
    set(_cjk_font "${MUPDF_SOURCE_DIR}/resources/fonts/droid/DroidSansFallback.ttf")
    if(NOT EXISTS "${_cjk_font}")
        message(FATAL_ERROR "MuPDF CJK fallback font not found: ${_cjk_font}")
    endif()

    set(_resource_objects "")
    foreach(_font IN LISTS _base14_fonts _cjk_font)
        get_filename_component(_name "${_font}" NAME_WE)
        get_filename_component(_extension "${_font}" LAST_EXT)
        string(SUBSTRING "${_extension}" 1 -1 _extension)
        string(REPLACE "-" "_" _symbol "${_name}")
        set(_obj "${CMAKE_CURRENT_BINARY_DIR}/mupdf-res/${_symbol}_${_extension}.obj")
        add_custom_command(
            OUTPUT "${_obj}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/mupdf-res"
            COMMAND $<TARGET_FILE:mupdf_bin2coff>
                    "${_font}" "${_obj}" "_binary_${_symbol}_${_extension}" x64
            DEPENDS "${_font}" mupdf_bin2coff
            COMMENT "Embedding MuPDF font ${_name}.${_extension}"
            VERBATIM)
        list(APPEND _resource_objects "${_obj}")
    endforeach()

    set_source_files_properties(${_resource_objects} PROPERTIES
        EXTERNAL_OBJECT TRUE
        GENERATED TRUE)

    add_library(mupdf_resources STATIC ${_resource_objects})
    set_target_properties(mupdf_resources PROPERTIES LINKER_LANGUAGE C)

    list(LENGTH _resource_objects _font_count)
    message(STATUS ">>> PDFer: MuPDF from ${MUPDF_SOURCE_DIR} (PDF only, ${_font_count} fallback fonts)")

    # 供 PDFer / 测试目标调用：头文件 + 库 + 系统库。
    function(pdfer_link_mupdf target)
        target_include_directories(${target} SYSTEM PRIVATE "${MUPDF_SOURCE_DIR}/include")
        # 必须排在 mupdf_* 之前：Qt6Pdf（PDFium）的 jpeg_* 符号要靠它解析，
        # 而 MuPDF 自带的 jpeg 已改名为 mpdf_jpeg_*，不会再抢先。
        if(TARGET Qt6::BundledLibjpeg)
            target_link_libraries(${target} PRIVATE Qt6::BundledLibjpeg)
        endif()
        target_link_libraries(${target} PRIVATE
            mupdf_core
            mupdf_jpeg
            mupdf_lcms
            mupdf_thirdparty
            mupdf_resources)
        # OCR 关闭时这两个目标不存在。
        if(TARGET mupdf_tesseract)
            target_link_libraries(${target} PRIVATE
                mupdf_tesseract
                mupdf_leptonica)
        endif()
        target_link_libraries(${target} PRIVATE ws2_32)
    endfunction()

    # Windows 下 OCR 是否可用由配置期决定：PDFER_ENABLE_OCR=ON 时
    # 一定创建了 mupdf_tesseract / mupdf_leptonica。
    function(pdfer_mupdf_check_ocr out_var)
        set(_has_ocr FALSE)
        if(TARGET mupdf_tesseract AND TARGET mupdf_leptonica)
            set(_has_ocr TRUE)
        endif()
        set(${out_var} ${_has_ocr} PARENT_SCOPE)
    endfunction()
endfunction()
